/*
 * comms.c -- the host link over UART0, shared by both boards.
 *
 * Three tasks, all on core 0 so that nothing here can ever compete with the
 * control loop on core 1:
 *
 *   rx  (prio CFG_PRIO_COMMS)  serial -> cmd_q
 *   tx  (prio CFG_PRIO_COMMS)  status_q -> serial (and on to MQTT)
 *   hb  (prio CFG_PRIO_COMMS)  a heartbeat every 1 s
 *
 * The rx/tx pair is the bi-directional queue exchange the spec asks for
 * (requirement 3): commands in on cmd_q, status out on status_q. Neither
 * queue is ever touched by an ISR and neither is ever written with a blocking
 * timeout by a control task.
 *
 * SHARING UART0 WITH THE LOG CONSOLE
 * UART0 is both our protocol link and the ESP_LOG console, which is a
 * deliberate choice: one USB cable per board, no extra wiring. Two things
 * make it work:
 *   1. Every protocol line starts with '{' and the host ignores lines that do
 *      not parse as JSON, so log output is simply filtered out.
 *   2. Both streams go through the same UART driver (uart_vfs_dev_use_driver)
 *      and stdout is line-buffered, so a log line cannot interleave into the
 *      middle of a protocol line and corrupt it.
 */

#include "comms.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "mqtt_link.h"
#include "protocol.h"

static const char *TAG = "comms";

/* ------------------------------------------------------------ module state */

#define UART_PORT        UART_NUM_0
#define UART_BAUD        115200
#define UART_RX_BUF      1024      /* driver ring buffer                   */
#define UART_TX_BUF      2048      /* big enough that a burst of telemetry
                                    * never makes the tx task block        */
#define LINE_BUF         PROTO_RT_LINE_MAX

static QueueHandle_t    s_cmd_q;
static QueueHandle_t    s_status_q;
static const char      *s_dev = "?";
static uint32_t         s_seq;          /* one sequence counter per device  */
static uint32_t         s_drops;
static SemaphoreHandle_t s_tx_mutex;    /* serialises writes to UART0       */

uint32_t comms_drops(void) { return s_drops; }

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* --------------------------------------------------------------- transmit  */

/*
 * The one place anything is written to UART0 by us. The mutex matters because
 * two tasks reach it: the tx task, and the stats task via comms_send_line()
 * for the `rt` message. Both are low priority and off the timed path, so
 * blocking briefly here cannot affect a deadline -- which is exactly why the
 * control tasks hand their work to a queue instead of writing serial
 * themselves.
 */
static void write_line(const char *json, size_t len)
{
    if (s_tx_mutex == NULL) {
        return;
    }
    if (xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(200)) != pdTRUE) {
        return;   /* cannot block forever on a reporting path */
    }

    /* One write call for the body and one for the newline would let a log
     * line land between them, so the newline is appended into the same call
     * wherever it fits. Static rather than on the stack, because the caller
     * may be the stats task already holding an `rt` line; the mutex we hold
     * makes it ours alone until the write is done. */
    static char buf[LINE_BUF + 2];
    size_t n = (len > LINE_BUF) ? LINE_BUF : len;
    memcpy(buf, json, n);
    buf[n++] = '\n';
    uart_write_bytes(UART_PORT, buf, n);

    xSemaphoreGive(s_tx_mutex);

    /* Everything we send to the host also goes to the cloud, so the MQTT
     * topic and the serial stream carry exactly the same telemetry and the
     * dashboard and Grafana cannot disagree. */
    mqtt_link_publish(json, len);
}

void comms_send_line(const char *json, size_t len)
{
    write_line(json, len);
}

/* Shared by the tx and heartbeat tasks. */
static void send_status(const status_msg_t *msg)
{
    char line[PROTO_LINE_MAX];
    int n = proto_encode_status(msg, s_dev, ++s_seq, line, sizeof(line));
    if (n > 0) {
        write_line(line, (size_t)n);
    } else {
        /* Encoding only fails on truncation, which would mean a struct and a
         * format string have drifted apart. Worth a log line, and it is safe
         * to log here: this task is priority 5 on core 0. */
        ESP_LOGW(TAG, "status type %d did not fit in %d bytes",
                 (int)msg->type, (int)sizeof(line));
    }
}

/* Task: drain status_q and serialise. Blocks on the queue forever, which is
 * fine and in fact wanted -- this task should consume no CPU when the board
 * has nothing to say.
 * Priority CFG_PRIO_COMMS (5), core 0. */
static void tx_task(void *arg)
{
    (void)arg;
    status_msg_t msg;

    for (;;) {
        if (xQueueReceive(s_status_q, &msg, portMAX_DELAY) == pdTRUE) {
            send_status(&msg);
        }
    }
}

/* ---------------------------------------------------------------- receive  */

/* Push an ack straight onto status_q. Used for lines we reject before any
 * control task sees them, so that every command gets exactly one ack. */
static void ack_bad_line(uint32_t id, const char *err)
{
    status_msg_t m = {
        .type = MSG_ACK,
        .ms   = now_ms(),
    };
    m.ack.id = id;
    m.ack.ok = false;
    strncpy(m.ack.err, err ? err : "bad", sizeof(m.ack.err) - 1);

    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        s_drops++;
    }
}

/*
 * One complete command line in, from serial or from MQTT: parse it and queue
 * it for the control task, or ack the error. Both paths call this, so a
 * command behaves identically whichever way it arrived.
 *
 * Never blocks: cmd_q is short (8) and the control task drains it every tick,
 * so a full queue means the host is flooding us. Dropping with an ack is
 * better than blocking the caller.
 */
void comms_submit_cmd(const char *line, size_t len)
{
    /* Anything that is not a JSON object is not for us. A human poking at
     * the port with a terminal, or the boot ROM's own output echoing back,
     * must not produce acks. */
    if (len == 0 || line[0] != '{' || s_cmd_q == NULL) {
        return;
    }

    cmd_msg_t    cmd;
    uint32_t     id  = 0;
    const char  *err = NULL;

    if (proto_parse_cmd(line, len, &cmd, &id, &err)) {
        if (xQueueSend(s_cmd_q, &cmd, 0) != pdTRUE) {
            ack_bad_line(id, "busy");
        }
    } else {
        ack_bad_line(id, err);
    }
}

/*
 * Task: read UART0 a byte at a time, assemble lines, parse and enqueue.
 *
 * Byte-at-a-time is deliberate rather than lazy: the driver's ring buffer
 * does the real buffering, we need to split on newlines anyway, and at 115200
 * baud the worst case is ~11 500 wake-ups a second on a task that is pinned
 * to the non-real-time core. The alternative -- reading blocks and scanning
 * them -- buys nothing here and makes the partial-line bookkeeping worse.
 *
 * Priority CFG_PRIO_COMMS (5), core 0.
 */
static void rx_task(void *arg)
{
    (void)arg;

    static char line[LINE_BUF];
    size_t len = 0;
    bool   overflow = false;

    for (;;) {
        uint8_t ch;
        int r = uart_read_bytes(UART_PORT, &ch, 1, portMAX_DELAY);
        if (r != 1) {
            continue;
        }

        if (ch == '\r') {
            continue;               /* tolerate CRLF from a Windows terminal */
        }

        if (ch != '\n') {
            if (len < sizeof(line) - 1) {
                line[len++] = (char)ch;
            } else {
                /* Remember that this line was too long and throw the whole
                 * thing away at the newline, rather than parsing a truncated
                 * prefix that might happen to be valid JSON. */
                overflow = true;
            }
            continue;
        }

        /* End of line. */
        if (overflow) {
            ESP_LOGW(TAG, "dropped an over-long input line");
            len = 0;
            overflow = false;
            continue;
        }
        if (len == 0) {
            continue;               /* blank line */
        }
        line[len] = '\0';

        comms_submit_cmd(line, len);
        len = 0;
    }
}

/* -------------------------------------------------------------- heartbeat  */

/*
 * Task: one `hb` every second, carrying uptime, link state and free heap.
 *
 * The host uses it to decide the board is alive; the board does not care
 * whether the host is listening. That asymmetry is requirement 6: the
 * heartbeat is a courtesy to the host, never a dependency of the control
 * loop. The free-heap figure is also the cheapest possible leak detector
 * during a 15-minute demo.
 *
 * Priority CFG_PRIO_COMMS (5), core 0.
 */
static void hb_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();

    for (;;) {
        char line[PROTO_LINE_MAX];
        int n = proto_encode_hb(s_dev, ++s_seq, now_ms(),
                                mqtt_link_wifi_set(), mqtt_link_wifi_up(),
                                mqtt_link_mqtt_up(),
                                (uint32_t)esp_get_free_heap_size(),
                                line, sizeof(line));
        if (n > 0) {
            write_line(line, (size_t)n);
        }

        xTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
    }
}

/* ------------------------------------------------------------------ start  */

void comms_start(QueueHandle_t cmd_q, QueueHandle_t status_q, const char *dev,
                 const task_cfg_t *cfg)
{
    /* status_q before cmd_q: comms_submit_cmd() can be called from the MQTT
     * task, and treats a non-NULL cmd_q as "ready", acks included. */
    s_status_q = status_q;
    s_dev      = dev;
    s_cmd_q    = cmd_q;

    s_tx_mutex = xSemaphoreCreateMutex();
    configASSERT(s_tx_mutex != NULL);

    const uart_config_t uart_cfg = {
        .baud_rate  = UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(UART_PORT, UART_RX_BUF, UART_TX_BUF,
                                        0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_PORT, &uart_cfg));

    /* Route printf/ESP_LOG through the same driver we transmit on. Without
     * this the log goes out via the ROM's blocking write path and can land in
     * the middle of one of our lines. */
    uart_vfs_dev_use_driver(UART_PORT);
    uart_vfs_dev_port_set_rx_line_endings(UART_PORT, ESP_LINE_ENDINGS_LF);
    uart_vfs_dev_port_set_tx_line_endings(UART_PORT, ESP_LINE_ENDINGS_LF);

    /* Line-buffer stdout so each log message reaches the UART as one write. */
    setvbuf(stdout, NULL, _IOLBF, 256);

    xTaskCreatePinnedToCore(rx_task, "comms_rx", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);
    xTaskCreatePinnedToCore(tx_task, "comms_tx", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);
    xTaskCreatePinnedToCore(hb_task, "comms_hb", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);

    ESP_LOGI(TAG, "host link up on UART0 at %d baud, dev=%s, prio %u core %d",
             UART_BAUD, dev, (unsigned)cfg->prio, (int)cfg->core);
}
