/*
 * lights_fsm.c -- the junction state machine (docs/DESIGN.md section 5).
 *
 * Pure logic: no FreeRTOS, no GPIO, no logging, no clock. See lights_fsm.h
 * for why, and test/test_lights_fsm.c for what that buys us.
 */

#include "lights_fsm.h"

#include <string.h>

#include "config.h"

/* ------------------------------------------------------------------- state */

static struct {
    fsm_state_t state;
    approach_t  served;            /* approach currently in the rotation  */
    uint32_t    elapsed_ms;        /* time spent in `state`               */
    uint32_t    duration_ms;       /* how long `state` lasts              */

    uint32_t    green_ms[APP_COUNT];  /* configured green per approach    */
    uint8_t     n_active;
    bool        rush;
    bool        running;
    bool        broadcast;
    bool        load;
    bool        ped_waiting;       /* crossing latched, not yet served    */
} s;

/* ---------------------------------------------------------------- helpers  */

/*
 * Which approaches are served, from docs/DESIGN.md section 5:
 *   n_active 2 -> N, E      3 -> N, E, S      4 -> N, E, S, W
 * Because approach_t is declared in that same order, "active" collapses to a
 * single comparison -- and that is the reason the enum order is fixed.
 */
bool fsm_approach_active(approach_t a)
{
    return (uint8_t)a < s.n_active;
}

/* Next approach in the fixed N -> E -> S -> W rotation, skipping inactive
 * ones. With the ordering above, skipping is just a modulo. */
static approach_t next_active(approach_t a)
{
    return (approach_t)(((uint8_t)a + 1u) % s.n_active);
}

/* The green this approach gets on its next green, including rush mode.
 * Read when GREEN is ENTERED, which is what makes a set_timing command take
 * effect at the next green rather than immediately. */
static uint32_t green_duration(approach_t a)
{
    if (s.rush && a == APP_N) {
        return CFG_RUSH_N_GREEN_MS;
    }
    return s.green_ms[a];
}

static void enter(fsm_state_t st, uint32_t duration_ms)
{
    s.state       = st;
    s.duration_ms = duration_ms;
    s.elapsed_ms  = 0;
}

static void enter_green(approach_t a)
{
    s.served = a;
    enter(FSM_GREEN, green_duration(a));
}

/* FSM_STOPPED and the crossing phases have no served approach of their own;
 * `served` is left alone so that when the junction restarts or the crossing
 * ends we still know where we were in the rotation. */
static void advance(void)
{
    switch (s.state) {
    case FSM_GREEN:
        enter(FSM_AMBER, CFG_AMBER_MS);
        break;

    case FSM_AMBER:
        enter(FSM_ALL_RED, CFG_ALL_RED_MS);
        break;

    case FSM_ALL_RED:
        /* The single decision point for the crossing: it is inserted here,
         * after the amber and the clearance gap, so no vehicle is ever asked
         * to stop suddenly and the junction is already empty. */
        if (s.ped_waiting) {
            s.ped_waiting = false;
            enter(FSM_PED_GREEN, CFG_PED_GREEN_MS);
        } else {
            enter_green(next_active(s.served));
        }
        break;

    case FSM_PED_GREEN:
        enter(FSM_PED_ALL_RED, CFG_ALL_RED_MS);
        break;

    case FSM_PED_ALL_RED:
        enter_green(next_active(s.served));
        break;

    case FSM_STOPPED:
    default:
        /* Stopped is terminal until a `start` command arrives. */
        break;
    }
}

/* ----------------------------------------------------------------- the API */

void fsm_init(void)
{
    memset(&s, 0, sizeof(s));

    for (int i = 0; i < APP_COUNT; i++) {
        s.green_ms[i] = CFG_GREEN_MS_DEFAULT;
    }
    s.n_active  = CFG_N_APPROACHES_DEFAULT;
    s.rush      = false;
    s.running   = false;
    s.broadcast = true;
    s.load      = false;
    s.served    = APP_N;

    /* Come up held in all-red. Nothing moves until the host says `start`, so
     * a board that resets mid-demo restarts safe rather than mid-phase. */
    enter(FSM_STOPPED, 0);
}

bool fsm_tick(uint32_t dt_ms)
{
    if (!s.running || s.state == FSM_STOPPED) {
        return false;
    }

    bool changed = false;
    s.elapsed_ms += dt_ms;

    /* A `while`, not an `if`: a dt larger than the current state's duration
     * must still land in the right state. On hardware dt is 10 ms and this
     * runs at most once; in a test it may step a whole cycle at a time. */
    while (s.elapsed_ms >= s.duration_ms) {
        s.elapsed_ms -= s.duration_ms;
        advance();
        changed = true;

        /* Defensive: a zero-duration state would spin here forever. No state
         * the machine can enter has one today (the minimum green is 2000 ms,
         * amber and all-red are fixed constants), but the loop should not
         * depend on that still being true after someone edits config.h. */
        if (s.duration_ms == 0) {
            break;
        }
    }
    return changed;
}

fsm_result_t fsm_command(const cmd_msg_t *cmd)
{
    switch (cmd->type) {
    case CMD_START:
        /* Always restart cleanly at North green, as section 5 specifies, so
         * that `stop` then `start` is a predictable demo step. */
        s.ped_waiting = false;
        s.running     = true;
        enter_green(APP_N);
        return FSM_OK;

    case CMD_STOP:
        s.running     = false;
        s.ped_waiting = false;
        enter(FSM_STOPPED, 0);
        return FSM_OK;

    case CMD_SET_TIMING:
        if ((uint8_t)cmd->approach >= APP_COUNT) {
            return FSM_ERR_RANGE;
        }
        if (cmd->value < CFG_GREEN_MS_MIN || cmd->value > CFG_GREEN_MS_MAX) {
            return FSM_ERR_RANGE;
        }
        /* Stored only. green_duration() picks it up when that approach next
         * enters GREEN, so a green already being shown is never shortened --
         * cutting a green short is how you get two cars into the middle of a
         * junction at the same time. */
        s.green_ms[cmd->approach] = cmd->value;
        return FSM_OK;

    case CMD_SET_APPROACHES:
        if (cmd->value < 2 || cmd->value > APP_COUNT) {
            return FSM_ERR_RANGE;
        }
        s.n_active = (uint8_t)cmd->value;
        /* If the approach being served has just been dropped from the
         * rotation, its current phase is allowed to finish; next_active() is
         * a modulo of the new count, so the rotation is already right from
         * the next green onwards. */
        return FSM_OK;

    case CMD_MODE:
        if (cmd->value > 1) {
            return FSM_ERR_RANGE;
        }
        /* Rush mode only lengthens North's green, and like set_timing it is
         * read at the next entry to green. */
        s.rush = (cmd->value == 1);
        return FSM_OK;

    case CMD_BROADCAST:
        if (cmd->value > 1) {
            return FSM_ERR_RANGE;
        }
        s.broadcast = (cmd->value == 1);
        return FSM_OK;

    case CMD_LOAD:
        if (cmd->value > 1) {
            return FSM_ERR_RANGE;
        }
        s.load = (cmd->value == 1);
        return FSM_OK;

    default:
        /* CMD_STATS, CMD_RT, CMD_LAMP_TEST and CMD_RESET_MODEL are not the
         * state machine's business; lights.c deals with them before it gets
         * here. Anything else is a host bug and earns err:"unknown". */
        return FSM_ERR_UNKNOWN;
    }
}

void fsm_request_crossing(void)
{
    /* Ignored while stopped (there is nothing to interrupt) and while the
     * crossing is already running -- that is the "repeat presses ignored"
     * rule: a second press must not queue a second crossing in the same
     * cycle. A press at any other time sets a latch that is already set, so
     * repeats before the crossing runs are free. */
    if (!s.running) {
        return;
    }
    if (s.state == FSM_PED_GREEN || s.state == FSM_PED_ALL_RED) {
        return;
    }
    s.ped_waiting = true;
}

void fsm_outputs(fsm_out_t *out)
{
    memset(out, 0, sizeof(*out));

    /* Default every vehicle lamp to red, then light the one exception. An
     * approach that is inactive, or simply waiting its turn, shows red --
     * which is what the physical lamp does too, since all 14 stay wired. */
    for (int i = 0; i < APP_COUNT; i++) {
        out->veh[i]      = LIGHT_RED;
        out->green_ms[i] = s.green_ms[i];
    }

    if (s.state == FSM_GREEN) {
        out->veh[s.served] = LIGHT_GREEN;
    } else if (s.state == FSM_AMBER) {
        out->veh[s.served] = LIGHT_AMBER;
    }

    out->ped   = (s.state == FSM_PED_GREEN) ? LIGHT_GREEN : LIGHT_RED;
    out->state = s.state;

    out->approach = s.served;
    out->light    = out->veh[s.served];

    out->remaining_ms = (s.duration_ms > s.elapsed_ms)
                            ? (s.duration_ms - s.elapsed_ms) : 0;

    out->ped_waiting = s.ped_waiting;
    out->n_active    = s.n_active;
    out->rush        = s.rush;
    out->running     = s.running;
    out->broadcast   = s.broadcast;
    out->load        = s.load;
}

void fsm_green_in_ms(int32_t out[APP_COUNT])
{
    for (int i = 0; i < APP_COUNT; i++) {
        out[i] = -1;
    }

    /* Stopped: we genuinely do not know when anything goes green next, and
     * saying so beats sending a number the car would count down to nothing.
     * The car reports eta_green_ms:null in the same situation. */
    if (!s.running || s.state == FSM_STOPPED) {
        return;
    }

    uint32_t acc = (s.duration_ms > s.elapsed_ms)
                       ? (s.duration_ms - s.elapsed_ms) : 0;

    /* A latched crossing pushes every remaining green back by the whole
     * pedestrian phase. Accounting for it here is what keeps the broadcast
     * honest when someone presses the button during the demo. */
    const uint32_t ped_extra = s.ped_waiting
                                   ? (CFG_PED_GREEN_MS + CFG_ALL_RED_MS) : 0;

    switch (s.state) {
    case FSM_GREEN:       acc += CFG_AMBER_MS + CFG_ALL_RED_MS + ped_extra; break;
    case FSM_AMBER:       acc += CFG_ALL_RED_MS + ped_extra;                break;
    case FSM_ALL_RED:     acc += ped_extra;                                 break;
    case FSM_PED_GREEN:   acc += CFG_ALL_RED_MS;                            break;
    case FSM_PED_ALL_RED: /* the next green follows immediately */          break;
    default:              return;
    }

    /* `acc` is now the time until the next approach's green begins. Walk the
     * rotation once, adding each approach's full phase as we pass it; one lap
     * visits every active approach exactly once, including the one being
     * served, which correctly yields the time to its *next* green. */
    approach_t a = next_active(s.served);
    for (uint8_t i = 0; i < s.n_active; i++) {
        out[a] = (int32_t)acc;
        acc += green_duration(a) + CFG_AMBER_MS + CFG_ALL_RED_MS;
        a = next_active(a);
    }

    /* An approach that is green right now is 0 ms away, not a whole lap. */
    if (s.state == FSM_GREEN) {
        out[s.served] = 0;
    }
}
