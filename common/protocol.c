/*
 * protocol.c -- JSON <-> structs for every message in docs/DESIGN.md
 * section 7.
 *
 * Direction asymmetry, on purpose:
 *
 *  - ENCODING is hand-rolled snprintf into a caller-supplied buffer. We
 *    control the exact shape of every outgoing message, the sizes are bounded
 *    by PROTO_LINE_MAX, and doing it this way means the transmit path makes
 *    no heap allocation at all. On a board that is also running a 10 ms
 *    control loop, not churning the heap ten times a second is worth more
 *    than the tidiness of building a cJSON tree and printing it.
 *
 *  - DECODING uses cJSON. Incoming text is the one thing we do not control:
 *    it arrives from a laptop, an MQTT broker or a human typing into a serial
 *    terminal, and hand-rolling a tolerant parser for that is exactly the
 *    sort of code that ends up with a buffer overrun in it.
 *
 * No floats are formatted anywhere. `conf` and `cpu` are carried as integer
 * percent / per-mille and printed as "%u.%02u", which keeps the float
 * formatting code out of the image and makes the output byte-identical every
 * time.
 */

#include "protocol.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"

/* ------------------------------------------------------------------- names */

static const char *const APPROACH_NAMES[APP_COUNT] = { "N", "E", "S", "W" };
static const char *const LIGHT_NAMES[]             = { "RED", "AMBER", "GREEN" };

const char *proto_approach_name(approach_t a)
{
    return ((uint8_t)a < APP_COUNT) ? APPROACH_NAMES[a] : "?";
}

const char *proto_light_name(light_t l)
{
    return ((uint8_t)l <= LIGHT_GREEN) ? LIGHT_NAMES[l] : "?";
}

/* A JSON boolean literal, so the format strings stay readable. */
static const char *jb(bool v) { return v ? "true" : "false"; }

/* ---------------------------------------------------------------- encoding */

/* Every encoder returns the byte count, or -1 if the message would not fit.
 * snprintf tells us about truncation by returning the length it WANTED, so a
 * single check catches it; a truncated line would be invalid JSON and the
 * host would silently drop it, which is much harder to debug than a counted
 * failure here. */
static int finish(int n, size_t out_len)
{
    return (n < 0 || (size_t)n >= out_len) ? -1 : n;
}

int proto_encode_status(const status_msg_t *msg, const char *dev, uint32_t seq,
                        char *out, size_t out_len)
{
    int n = 0;

    switch (msg->type) {
    case MSG_STATE: {
        const char *mode = msg->state.rush ? "rush" : "normal";
        n = snprintf(out, out_len,
                     "{\"t\":\"state\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                     "\"approach\":\"%s\",\"light\":\"%s\",\"remaining_ms\":%lu,"
                     "\"ped\":\"%s\",\"ped_waiting\":%s,\"n_active\":%u,"
                     "\"mode\":\"%s\",\"running\":%s,\"broadcast\":%s,\"load\":%s,"
                     "\"green_ms\":[%lu,%lu,%lu,%lu]}",
                     dev, (unsigned long)seq, (unsigned long)msg->ms,
                     proto_approach_name(msg->state.approach),
                     proto_light_name(msg->state.light),
                     (unsigned long)msg->state.remaining_ms,
                     proto_light_name(msg->state.ped),
                     jb(msg->state.ped_waiting),
                     (unsigned)msg->state.n_active,
                     mode,
                     jb(msg->state.running),
                     jb(msg->state.broadcast),
                     jb(msg->state.load),
                     (unsigned long)msg->state.green_ms[APP_N],
                     (unsigned long)msg->state.green_ms[APP_E],
                     (unsigned long)msg->state.green_ms[APP_S],
                     (unsigned long)msg->state.green_ms[APP_W]);
        break;
    }

    case MSG_PRED: {
        /* eta_green_ms is -1 when the model cannot answer -- the junction is
         * stopped, the watched approach never goes green, or we have not seen
         * two full cycles yet. That becomes JSON `null`, not 0 or -1: the
         * dashboard has to be able to show "don't know" differently from
         * "go now", and a bare -1 would be a trap for whoever reads the
         * field next. */
        char eta[16];
        if (msg->pred.eta_green_ms < 0) {
            snprintf(eta, sizeof(eta), "null");
        } else {
            snprintf(eta, sizeof(eta), "%ld", (long)msg->pred.eta_green_ms);
        }

        const unsigned pct = (msg->pred.conf_pct > 100) ? 100 : msg->pred.conf_pct;

        n = snprintf(out, out_len,
                     "{\"t\":\"pred\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                     "\"watching\":\"%s\",\"light\":\"%s\",\"eta_green_ms\":%s,"
                     "\"conf\":%u.%02u,\"src\":\"%s\",\"cycles\":%u,"
                     "\"cycle_ms\":%lu,\"raw\":[%u,%u]}",
                     dev, (unsigned long)seq, (unsigned long)msg->ms,
                     proto_approach_name(msg->pred.watching),
                     proto_light_name(msg->pred.light),
                     eta,
                     pct / 100u, pct % 100u,
                     msg->pred.from_broadcast ? "broadcast" : "learned",
                     (unsigned)msg->pred.cycles,
                     (unsigned long)msg->pred.cycle_ms,
                     (unsigned)msg->pred.raw[0], (unsigned)msg->pred.raw[1]);
        break;
    }

    case MSG_ACK:
        /* An ack always carries the id it is answering, so the host can match
         * it to the control that sent the command. `err` is only present when
         * ok is false, which keeps the common case short. */
        if (msg->ack.ok) {
            n = snprintf(out, out_len,
                         "{\"t\":\"ack\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                         "\"id\":%lu,\"ok\":true}",
                         dev, (unsigned long)seq, (unsigned long)msg->ms,
                         (unsigned long)msg->ack.id);
        } else {
            n = snprintf(out, out_len,
                         "{\"t\":\"ack\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                         "\"id\":%lu,\"ok\":false,\"err\":\"%s\"}",
                         dev, (unsigned long)seq, (unsigned long)msg->ms,
                         (unsigned long)msg->ack.id, msg->ack.err);
        }
        break;

    case MSG_STATS:
        n = snprintf(out, out_len,
                     "{\"t\":\"stats\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                     "\"period_us\":{\"min\":%lu,\"avg\":%lu,\"max\":%lu},"
                     "\"exec_us\":{\"max\":%lu},\"misses\":%lu,\"drops\":%lu,"
                     "\"load\":%s,\"hist\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
                     dev, (unsigned long)seq, (unsigned long)msg->ms,
                     (unsigned long)msg->stats.min_us,
                     (unsigned long)msg->stats.avg_us,
                     (unsigned long)msg->stats.max_us,
                     (unsigned long)msg->stats.exec_max_us,
                     (unsigned long)msg->stats.misses,
                     (unsigned long)msg->stats.drops,
                     jb(msg->stats.load),
                     msg->stats.hist[0], msg->stats.hist[1],
                     msg->stats.hist[2], msg->stats.hist[3],
                     msg->stats.hist[4], msg->stats.hist[5],
                     msg->stats.hist[6], msg->stats.hist[7]);
        break;

    default:
        return -1;
    }

    return finish(n, out_len);
}

int proto_encode_hb(const char *dev, uint32_t seq, uint32_t ms,
                    bool wifi_set, bool wifi, bool mqtt, uint32_t heap,
                    char *out, size_t out_len)
{
    int n = snprintf(out, out_len,
                     "{\"t\":\"hb\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                     "\"wifi_set\":%s,\"wifi\":%s,\"mqtt\":%s,\"heap\":%lu}",
                     dev, (unsigned long)seq, (unsigned long)ms,
                     jb(wifi_set), jb(wifi), jb(mqtt), (unsigned long)heap);
    return finish(n, out_len);
}

int proto_encode_rt(const char *dev, uint32_t seq, uint32_t ms,
                    const char *tasks_json, char *out, size_t out_len)
{
    int n = snprintf(out, out_len,
                     "{\"t\":\"rt\",\"dev\":\"%s\",\"seq\":%lu,\"ms\":%lu,"
                     "\"tasks\":[%s]}",
                     dev, (unsigned long)seq, (unsigned long)ms, tasks_json);
    return finish(n, out_len);
}

/* ---------------------------------------------------------------- decoding */

/* Command names exactly as they appear on the wire, indexed by cmd_type_t so
 * the table and the enum cannot drift apart silently. */
static const char *const CMD_NAMES[] = {
    "start", "stop", "set_timing", "set_approaches", "mode",
    "broadcast", "load", "stats", "rt", "reset_model", "lamp_test",
    "pin_dump"
};

/* Accept an on/off style value written any of the three ways a human or a
 * dashboard might send it: "on"/"off", true/false, or 1/0. Being generous
 * here costs nothing and saves an argument about whose client is wrong. */
static bool parse_onoff(const cJSON *v, uint32_t *out)
{
    if (cJSON_IsBool(v))   { *out = cJSON_IsTrue(v) ? 1u : 0u; return true; }
    if (cJSON_IsNumber(v)) { *out = (v->valueint != 0) ? 1u : 0u; return true; }
    if (cJSON_IsString(v) && v->valuestring) {
        if (strcmp(v->valuestring, "on")  == 0) { *out = 1u; return true; }
        if (strcmp(v->valuestring, "off") == 0) { *out = 0u; return true; }
    }
    return false;
}

/* An approach as "N"/"E"/"S"/"W" (what the protocol documents) or as a bare
 * index (handy from a script). */
static bool parse_approach(const cJSON *v, approach_t *out)
{
    if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint < APP_COUNT) {
        *out = (approach_t)v->valueint;
        return true;
    }
    if (cJSON_IsString(v) && v->valuestring) {
        for (int i = 0; i < APP_COUNT; i++) {
            if (strcmp(v->valuestring, APPROACH_NAMES[i]) == 0) {
                *out = (approach_t)i;
                return true;
            }
        }
    }
    return false;
}

bool proto_parse_cmd(const char *line, size_t len, cmd_msg_t *out,
                     uint32_t *out_id, const char **out_err)
{
    *out_id  = 0;
    *out_err = "badjson";

    /* cJSON_ParseWithLength keeps us honest about the buffer bounds: the RX
     * task hands us a slice of its line buffer, which is not guaranteed to
     * have anything useful after `len`. */
    cJSON *root = cJSON_ParseWithLength(line, len);
    if (root == NULL) {
        return false;
    }

    bool ok = false;
    memset(out, 0, sizeof(*out));

    /* Pull the id out first and before any other validation, so that even a
     * command we are about to reject can be acked against its id. A host left
     * waiting forever for an ack is a worse failure than a rejected
     * command. */
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (cJSON_IsNumber(id) && id->valuedouble >= 0) {
        *out_id  = (uint32_t)id->valuedouble;
        out->id  = *out_id;
    }

    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "t");
    if (!cJSON_IsString(t) || t->valuestring == NULL ||
        strcmp(t->valuestring, "cmd") != 0) {
        *out_err = "not_a_cmd";
        goto done;
    }

    const cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (!cJSON_IsString(c) || c->valuestring == NULL) {
        *out_err = "no_cmd";
        goto done;
    }

    int found = -1;
    for (int i = 0; i < (int)(sizeof(CMD_NAMES) / sizeof(CMD_NAMES[0])); i++) {
        if (strcmp(c->valuestring, CMD_NAMES[i]) == 0) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        *out_err = "unknown";
        goto done;
    }
    out->type = (cmd_type_t)found;

    /* Per-command arguments. Commands not listed here take none, and any
     * extra fields on them are ignored as section 7 requires. */
    switch (out->type) {
    case CMD_SET_TIMING: {
        const cJSON *ap = cJSON_GetObjectItemCaseSensitive(root, "approach");
        const cJSON *gm = cJSON_GetObjectItemCaseSensitive(root, "green_ms");
        if (!parse_approach(ap, &out->approach) || !cJSON_IsNumber(gm)) {
            *out_err = "bad_args";
            goto done;
        }
        if (gm->valuedouble < 0) {
            *out_err = "range";
            goto done;
        }
        /* The 2000-30000 ms range check itself lives in the FSM, not here:
         * it is a property of the junction, not of the wire format, and
         * keeping it there means it is covered by the FSM's own tests. */
        out->value = (uint32_t)gm->valuedouble;
        break;
    }

    case CMD_SET_APPROACHES: {
        const cJSON *nn = cJSON_GetObjectItemCaseSensitive(root, "n");
        if (!cJSON_IsNumber(nn)) {
            *out_err = "bad_args";
            goto done;
        }
        out->value = (nn->valueint < 0) ? 0u : (uint32_t)nn->valueint;
        break;
    }

    case CMD_MODE: {
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "mode");
        if (!cJSON_IsString(m) || m->valuestring == NULL) {
            *out_err = "bad_args";
            goto done;
        }
        if (strcmp(m->valuestring, "normal") == 0) {
            out->value = 0u;
        } else if (strcmp(m->valuestring, "rush") == 0) {
            out->value = 1u;
        } else {
            *out_err = "range";
            goto done;
        }
        break;
    }

    case CMD_BROADCAST:
    case CMD_LOAD: {
        /* Both take the same on/off argument, under the command's own name
         * ("broadcast":"on") or under a generic "value", whichever the client
         * finds easier. */
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, CMD_NAMES[out->type]);
        if (v == NULL) {
            v = cJSON_GetObjectItemCaseSensitive(root, "value");
        }
        if (!parse_onoff(v, &out->value)) {
            *out_err = "bad_args";
            goto done;
        }
        break;
    }

    case CMD_LAMP_TEST: {
        /* Optional "approach": test just that head, slowly, to chase a
         * wiring fault. Absent means the original all-lamps test, which is
         * signalled with APP_COUNT -- one past the last real approach. */
        const cJSON *ap = cJSON_GetObjectItemCaseSensitive(root, "approach");
        if (ap == NULL) {
            out->approach = APP_COUNT;
        } else if (!parse_approach(ap, &out->approach)) {
            *out_err = "bad_args";
            goto done;
        }
        break;
    }

    default:
        /* start, stop, stats, rt, reset_model, pin_dump: no arguments. */
        break;
    }

    *out_err = NULL;
    ok = true;

done:
    cJSON_Delete(root);
    return ok;
}
