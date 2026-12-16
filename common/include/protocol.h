/*
 * protocol.h -- the shared contract between the junction board, the car board
 * and the Python host. Everything that crosses a module, board or process
 * boundary is declared here and nowhere else.
 *
 * See docs/DESIGN.md sections 7 (wire protocol) and 8 (shared types).
 *
 * Wire format: newline-delimited JSON over UART0 at 115200 baud. UART0 is also
 * the log console, so the rule that makes the two coexist is:
 *   EVERY protocol line starts with '{', and nothing else ever does.
 * The host throws away any line that does not parse as JSON.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>   /* size_t, used by the encode/parse prototypes */
#include <stdint.h>

/* ---------------------------------------------------------------- geometry */

/* Approaches are served in this order, which is also the array order used by
 * green_ms[], green_in_ms[] and the dashboard. Do not reorder: the host and
 * the ESP-NOW packet both index by these values. */
typedef enum { APP_N, APP_E, APP_S, APP_W, APP_COUNT } approach_t;

typedef enum { LIGHT_RED, LIGHT_AMBER, LIGHT_GREEN } light_t;

/* --------------------------------------------------------------- commands  */

/* Commands the host may send. Both boards share the enum so that protocol.c
 * can parse any command for either board; a board rejects the ones it does not
 * implement with ack ok:false err:"unknown". */
typedef enum {
    CMD_START, CMD_STOP, CMD_SET_TIMING, CMD_SET_APPROACHES, CMD_MODE,
    CMD_BROADCAST, CMD_LOAD, CMD_STATS, CMD_RT, CMD_RESET_MODEL,
    CMD_LAMP_TEST, CMD_PIN_DUMP
} cmd_type_t;

typedef struct {
    uint32_t   id;        /* echoed in the ack so the host can match them up */
    cmd_type_t type;
    approach_t approach;  /* CMD_SET_TIMING; CMD_LAMP_TEST, where APP_COUNT
                           * means "every lamp" (no approach given) */
    uint32_t   value;     /* green_ms, approach count, mode (0 normal,
                           * 1 rush) or on/off -- see protocol.c */
} cmd_msg_t;

/* --------------------------------------------------------------- telemetry */

typedef enum { MSG_STATE, MSG_PRED, MSG_ACK, MSG_STATS } msg_type_t;

/* Control-loop timing evidence (docs/DESIGN.md section 10). Filled in by
 * common/timing.c from the hard real-time loop, reported by the low-priority
 * stats task so that the timed path never formats or logs anything. */
typedef struct {
    uint32_t min_us, avg_us, max_us, exec_max_us, misses, drops;
    bool     load;
    uint16_t hist[8];     /* period buckets; bucket bounds live in config.h */
} timing_stats_t;

/* The one message type that travels on status_q. A tagged union keeps the
 * queue a fixed-size object, so no producer ever allocates and the queue copy
 * is a plain memcpy -- important because the producers include tasks that are
 * not allowed to block. */
typedef struct {
    msg_type_t type;
    uint32_t   ms;        /* device uptime when the message was produced */
    union {
        struct { approach_t approach; light_t light; uint32_t remaining_ms; light_t ped; bool ped_waiting;
                 uint8_t n_active; bool rush, running, broadcast, load; uint32_t green_ms[APP_COUNT]; } state;
        struct { approach_t watching; /* which approach this car is parked on */
                 light_t light; int32_t eta_green_ms; /* -1 = unknown */ uint8_t conf_pct; bool from_broadcast;
                 uint16_t cycles; uint32_t cycle_ms; uint16_t raw[2]; } pred;
        struct { uint32_t id; bool ok; char err[24]; } ack;
        timing_stats_t stats;
    };
} status_msg_t;

/* Car only: one LDR edge, sensor task -> prediction task over event_q. */
typedef struct {
    light_t lamp;         /* LIGHT_RED or LIGHT_GREEN: which sensor fired */
    bool    on;
    int64_t t_us;         /* esp_timer_get_time() at the debounced edge */
} light_event_t;

/* Junction -> car over ESP-NOW ("connected mode"). Packed and versioned
 * because it is a binary struct crossing a radio link between two separately
 * flashed boards: a receiver that sees an unexpected version must drop it
 * rather than misread it. */
typedef struct __attribute__((packed)) {
    uint8_t  version;                 /* 1 */
    uint8_t  approach;                /* approach_t currently served */
    uint8_t  light;                   /* light_t of that approach */
    uint32_t remaining_ms;
    int32_t  green_in_ms[APP_COUNT];  /* per approach: 0 while green, -1 if inactive */
    uint32_t seq;
} espnow_phase_t;

#define ESPNOW_PHASE_VERSION 1

/* ------------------------------------------------------- JSON (protocol.c) */

/* Longest line we will ever emit or accept. 256 bytes covers every message in
 * DESIGN.md section 7 except `rt`, which carries one object per task and is
 * allowed up to PROTO_RT_LINE_MAX. 2048, not 1024: on the real boards `rt`
 * lists about 18 tasks (ours plus the IDF's WiFi, lwIP, MQTT, ipc, timer and
 * idle tasks) at ~70 bytes each, which does not fit in 1024. */
#define PROTO_LINE_MAX    256
#define PROTO_RT_LINE_MAX 2048

/* Serialise `msg` into `out` as one JSON object (no trailing newline).
 * Returns the number of bytes written, or -1 on error / truncation. */
int proto_encode_status(const status_msg_t *msg, const char *dev, uint32_t seq,
                        char *out, size_t out_len);

/* Serialise a heartbeat. `wifi_set` says whether an SSID is configured at
 * all, so the host can show "WiFi not set up" instead of just "offline". */
int proto_encode_hb(const char *dev, uint32_t seq, uint32_t ms,
                    bool wifi_set, bool wifi, bool mqtt, uint32_t heap,
                    char *out, size_t out_len);

/* Wrap a pre-built runtime-stats task array (already-formatted JSON objects,
 * comma separated) into a complete `rt` line. */
int proto_encode_rt(const char *dev, uint32_t seq, uint32_t ms,
                    const char *tasks_json, char *out, size_t out_len);

/* Parse one host command line. Returns true and fills `out` on success.
 * On a parse failure or an unrecognised command it returns false and, when the
 * line at least contained an `id`, sets *out_id so the caller can still ack
 * with err:"unknown" -- the host must never be left waiting for an ack. */
bool proto_parse_cmd(const char *line, size_t len, cmd_msg_t *out,
                     uint32_t *out_id, const char **out_err);

/* Human-readable names, shared so the device and the dashboard agree. */
const char *proto_approach_name(approach_t a);
const char *proto_light_name(light_t l);
