/*
 * rtstats.c -- the reporting task: `stats` every second, `rt` on request.
 *
 * Priority 2 on core 0, the lowest-priority task that does real work. That is
 * the point: everything it does is formatting and reporting, so it must lose
 * to every control, comms and network task on the board. If the junction is
 * busy, the right outcome is a late statistics line, never a late lamp.
 *
 * It is also the only task that formats the `rt` message, which is built as
 * text straight from the FreeRTOS task list rather than through a struct --
 * the task list is variable length and already lives in a buffer, so pushing
 * it through status_q would mean sizing that queue for the worst case.
 */

#include "rtstats.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "comms.h"
#include "protocol.h"
#include "timing.h"

static const char *TAG = "rtstats";

static QueueHandle_t s_status_q;
static const char   *s_dev = "?";
static uint32_t      s_seq_rt;

/* Set by a control task and cleared here. A plain bool is enough: a request
 * that arrives twice before we service it should produce one report, and
 * `volatile` keeps the compiler from caching it across the loop. */
static volatile bool s_want_rt;
static volatile bool s_want_stats;
static volatile bool s_want_diag;

static void (*s_diag_fn)(void);

void rtstats_request_rt(void)    { s_want_rt = true; }
void rtstats_request_stats(void) { s_want_stats = true; }

void rtstats_set_diag(void (*fn)(void)) { s_diag_fn = fn; }
void rtstats_request_diag(void)         { s_want_diag = true; }

/* ----------------------------------------------------------------- `stats` */

static void send_stats(void)
{
    status_msg_t m = { .type = MSG_STATS };
    m.ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    timing_get(&m.stats);

    /* Timeout 0 even here. This task is allowed to block, but a full
     * status_q means the host link is backed up, and in that situation the
     * newest statistics line is worth more than queuing an old one. */
    if (xQueueSend(s_status_q, &m, 0) != pdTRUE) {
        timing_note_drop();
    }
}

/* -------------------------------------------------------------------- `rt` */

#if (configUSE_TRACE_FACILITY == 1) && (configGENERATE_RUN_TIME_STATS == 1)

/* How many tasks we are prepared to describe. The two boards run about 18
 * including the IDF's own (ipc, wifi, tiptap, mqtt, idle); 24 leaves room. */
#define RT_MAX_TASKS 24

/* Room left in the `rt` line for everything round the task list:
 * {"t":"rt","dev":"junction","seq":4294967295,"ms":4294967295,"tasks":[]}
 * is 72 bytes at its longest. */
#define RT_ENVELOPE_RESERVE 96

/*
 * Build the `tasks` array for the `rt` message from uxTaskGetSystemState().
 *
 * We use uxTaskGetSystemState() rather than vTaskGetRunTimeStats(), even
 * though the latter is the function the spec names, because the formatted
 * text version loses the per-task core and gives percentages already rounded
 * to whole numbers. The raw snapshot gives us the run-time counter, the stack
 * high-water mark, the priority and the core affinity, which is exactly the
 * set of numbers the resource slide needs.
 */
static void send_rt(void)
{
    static TaskStatus_t tasks[RT_MAX_TASKS];

    /* configRUN_TIME_COUNTER_TYPE, not uint32_t: sdkconfig.defaults selects
     * the 64-bit counter so that a long demo cannot wrap it. */
    configRUN_TIME_COUNTER_TYPE total_run_time = 0;
    const UBaseType_t n = uxTaskGetSystemState(tasks, RT_MAX_TASKS,
                                               &total_run_time);
    if (n == 0 || total_run_time == 0) {
        ESP_LOGW(TAG, "no run-time stats available");
        return;
    }

    /* Static, not on the stack: two PROTO_RT_LINE_MAX buffers would take
     * 4 KB, the whole of this task's stack. Only this task ever calls
     * send_rt(), so sharing them between calls is safe.
     * The body is kept RT_ENVELOPE_RESERVE short of the line so that the
     * envelope proto_encode_rt() wraps round it always fits too. */
    static char body[PROTO_RT_LINE_MAX - RT_ENVELOPE_RESERVE];
    static char line[PROTO_RT_LINE_MAX];
    size_t used = 0;
    body[0] = '\0';   /* an empty list if no task fits */

    for (UBaseType_t i = 0; i < n; i++) {
        /* CPU share in per-mille, so it can be printed as a 1-decimal
         * percentage without touching a float. */
        const uint32_t permille =
            (uint32_t)(((uint64_t)tasks[i].ulRunTimeCounter * 1000u) / total_run_time);

        /* xTaskGetCoreID() rather than TaskStatus_t::xCoreID, which only
         * exists when configTASKLIST_INCLUDE_COREID is set. It returns
         * tskNO_AFFINITY for an unpinned task; report that as -1 so the
         * dashboard can show that it floats rather than claim core 0. */
        const BaseType_t affinity = xTaskGetCoreID(tasks[i].xHandle);
        const int core = (affinity == tskNO_AFFINITY) ? -1 : (int)affinity;

        const int w = snprintf(body + used, sizeof(body) - used,
                               "%s{\"name\":\"%s\",\"prio\":%u,\"core\":%d,"
                               "\"cpu\":%lu.%lu,\"stack_free\":%lu}",
                               (used == 0) ? "" : ",",
                               tasks[i].pcTaskName,
                               (unsigned)tasks[i].uxCurrentPriority,
                               core,
                               (unsigned long)(permille / 10u),
                               (unsigned long)(permille % 10u),
                               /* high-water mark is in StackType_t units; on ESP-IDF that
                                * is uint8_t, so this is bytes already (x1) */
                               (unsigned long)(tasks[i].usStackHighWaterMark * sizeof(StackType_t)));

        if (w < 0 || (size_t)w >= sizeof(body) - used) {
            /* Out of room: stop cleanly rather than emit half an object.
             * Truncating the list is fine -- it is sorted by nothing in
             * particular and the dashboard shows what it is given. */
            break;
        }
        used += (size_t)w;
    }

    const int len = proto_encode_rt(s_dev, ++s_seq_rt,
                                    (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS),
                                    body, line, sizeof(line));
    if (len > 0) {
        /* Straight out of this task rather than through status_q, because an
         * `rt` line can be four times PROTO_LINE_MAX and status_msg_t is a
         * fixed-size queue item. comms_send_line() takes the UART mutex,
         * which this task is allowed to wait on. */
        comms_send_line(line, (size_t)len);
    } else {
        ESP_LOGW(TAG, "rt line did not fit (%u tasks)", (unsigned)n);
    }
}

#else   /* run-time stats compiled out */

static void send_rt(void)
{
    ESP_LOGW(TAG, "rt unavailable: enable FREERTOS_GENERATE_RUN_TIME_STATS");
}

#endif

/* ------------------------------------------------------------------- task  */

/*
 * Priority CFG_PRIO_RTSTATS (2), core 0 (CFG_CORE_COMMS).
 *
 * Wakes every 100 ms so that an `rt` or `stats` request is answered promptly
 * without needing a queue of its own, and emits `stats` once a second.
 */
static void rtstats_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    uint32_t   ticks_to_stats = 0;

    for (;;) {
        if (s_want_rt) {
            s_want_rt = false;
            send_rt();
        }
        if (s_want_diag) {
            s_want_diag = false;
            if (s_diag_fn != NULL) {
                s_diag_fn();
                /* Any diagnostic may have disturbed the loop it is reporting
                 * on -- printing a screenful holds the UART and the console
                 * lock for a while. Discard the measurements that span it, so
                 * the evidence we capture always describes normal running.
                 * The measuring loop performs the clear itself. */
                timing_request_reset();
            } else {
                ESP_LOGW(TAG, "no diagnostic registered on this board");
            }
        }
        if (s_want_stats) {
            s_want_stats = false;
            send_stats();
            ticks_to_stats = 0;
        }

        /* 10 wake-ups of 100 ms = the 1 s periodic `stats`. */
        if (++ticks_to_stats >= 10) {
            ticks_to_stats = 0;
            send_stats();
        }

        xTaskDelayUntil(&last, pdMS_TO_TICKS(100));
    }
}

void rtstats_start(QueueHandle_t status_q, const char *dev,
                   const task_cfg_t *cfg)
{
    s_status_q = status_q;
    s_dev      = dev;

    xTaskCreatePinnedToCore(rtstats_task, "rtstats", cfg->stack, NULL,
                            cfg->prio, NULL, cfg->core);

    ESP_LOGI(TAG, "reporting task up, prio %u core %d",
             (unsigned)cfg->prio, (int)cfg->core);
}
