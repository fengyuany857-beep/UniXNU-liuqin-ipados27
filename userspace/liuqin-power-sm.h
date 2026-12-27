// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure, portable state machine for org.unixnu.liuqin.power (zero steady-state fork coordinator).
// Shared verbatim between userspace/liuqin-power.c (macOS 27.3 arm64e) and host tests.
#ifndef LIUQIN_POWER_SM_H
#define LIUQIN_POWER_SM_H

#include <stdint.h>
#include <string.h>

#define LIUQIN_POWER_NS_PER_SEC          1000000000ULL
#define LIUQIN_POWER_POLL_NS             (1ULL * LIUQIN_POWER_NS_PER_SEC)
#define LIUQIN_POWER_GRACE_NS            (6ULL * LIUQIN_POWER_NS_PER_SEC)
#define LIUQIN_POWER_WAKE_ACTIVITY_NS    (2ULL * LIUQIN_POWER_NS_PER_SEC)
#define LIUQIN_POWER_IDLE_MISS_LIMIT     2

enum {
    LIUQIN_SCREEN_READ_ERR = -1,
    LIUQIN_SCREEN_ON       = 0,
    LIUQIN_SCREEN_OFF      = 1,
};

enum {
    LIUQIN_DISP_UNKNOWN = 0,
    LIUQIN_DISP_ON      = 1,
    LIUQIN_DISP_OFF     = 2,
};

enum {
    LIUQIN_ACT_NONE                  = 0u,
    LIUQIN_ACT_DISPLAY_SLEEP_NOW     = 1u << 0,
    LIUQIN_ACT_DECLARE_USER_ACTIVITY = 1u << 1,
    LIUQIN_ACT_RELEASE_USER_ACTIVITY = 1u << 2,
    LIUQIN_ACT_WRITE_SCREEN_OFF_1    = 1u << 3,
};

typedef struct LiuqinPowerState {
    int initialized;
    int prev_screen_off;
    int seen_display_on;
    int grace_active;
    uint64_t grace_start_ns;
    int idle_miss_count;
    int wake_activity_held;
    uint64_t wake_activity_start_ns;
    uint64_t ticks;
    uint64_t edges_to_dark;
    uint64_t edges_to_lit;
    uint64_t natural_sleep_writes;
    uint64_t sysctl_errors;
    uint64_t disp_unknowns;
} LiuqinPowerState;

static inline void liuqin_power_init(LiuqinPowerState *st)
{
    st->initialized = 0;
    st->prev_screen_off = 0;
    st->seen_display_on = 0;
    st->grace_active = 0;
    st->grace_start_ns = 0;
    st->idle_miss_count = 0;
    st->wake_activity_held = 0;
    st->wake_activity_start_ns = 0;
    st->ticks = 0;
    st->edges_to_dark = 0;
    st->edges_to_lit = 0;
    st->natural_sleep_writes = 0;
    st->sysctl_errors = 0;
    st->disp_unknowns = 0;
}

static inline void liuqin_power_note_write_result(LiuqinPowerState *st, int write_ok)
{
    if (write_ok) {
        st->prev_screen_off = LIUQIN_SCREEN_OFF;
        st->idle_miss_count = 0;
        st->grace_active = 0;
    } else {
        /* Keep prev_screen_off=0 and require fresh consecutive confirmation before retry. */
        st->prev_screen_off = LIUQIN_SCREEN_ON;
        st->idle_miss_count = 0;
    }
}

/* One parsed assertion record, shared verbatim between the daemon's IOKit
 * extraction (userspace/liuqin-power.c) and the host tests. An empty proc/type/
 * name field marks an unreadable (malformed) record that carries no observation. */
typedef struct LiuqinPowerAssertion {
    char proc[128];
    char type[128];
    char name[256];
} LiuqinPowerAssertion;

/* Classify a flat set of assertion records into a display state.
 *
 * LIUQIN_DISP_ON      powerd's display-on assertion is present.
 * LIUQIN_DISP_OFF     powerd is observable (>=1 valid powerd record) but the
 *                     display-on assertion is absent -- a *positive* dark signal.
 * LIUQIN_DISP_UNKNOWN no valid observation: empty set, no recognizable powerd
 *                     record, or only malformed entries. Never treated as dark,
 *                     so two consecutive rounds cannot request a backlight-off.
 */
static inline int liuqin_power_classify_display(const LiuqinPowerAssertion *assertions, size_t count,
                                                const char *proc_name,
                                                const char *assert_type,
                                                const char *assert_needle)
{
    int powerd_seen = 0;
    int display_on = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!assertions[i].proc[0] || !assertions[i].type[0] || !assertions[i].name[0]) {
            continue; /* malformed entry: not a valid observation */
        }
        if (strcmp(assertions[i].proc, proc_name) == 0) {
            powerd_seen = 1;
            if (strcmp(assertions[i].type, assert_type) == 0 &&
                strstr(assertions[i].name, assert_needle) != NULL) {
                display_on = 1;
            }
        }
    }
    if (display_on) return LIUQIN_DISP_ON;
    if (powerd_seen) return LIUQIN_DISP_OFF;
    return LIUQIN_DISP_UNKNOWN;
}

static inline void liuqin_power_note_activity_result(LiuqinPowerState *st, uint64_t now_ns, int declared_ok)
{
    if (declared_ok) {
        st->wake_activity_held = 1;
        st->wake_activity_start_ns = now_ns;
    } else {
        st->wake_activity_held = 0;
        st->wake_activity_start_ns = 0;
    }
}

static inline uint32_t liuqin_power_step(LiuqinPowerState *st, uint64_t now_ns,
                                         int screen_off, int disp_state)
{
    uint32_t actions = LIUQIN_ACT_NONE;
    st->ticks++;

    /* Release wake user-activity assertion once its monotonic hold window has elapsed. */
    if (st->wake_activity_held) {
        if (now_ns < st->wake_activity_start_ns) {
            /* Guard against any non-monotonic backward jump in caller clock. */
            st->wake_activity_start_ns = now_ns;
        } else if (now_ns - st->wake_activity_start_ns >= LIUQIN_POWER_WAKE_ACTIVITY_NS) {
            actions |= LIUQIN_ACT_RELEASE_USER_ACTIVITY;
            st->wake_activity_held = 0;
        }
    }

    /* Unknown / failed kernel sysctl read: preserve hardware state and clear miss counter. */
    if (screen_off != LIUQIN_SCREEN_ON && screen_off != LIUQIN_SCREEN_OFF) {
        st->sysctl_errors++;
        st->idle_miss_count = 0;
        return actions;
    }

    /* First valid sample after start/restart: synchronize baseline without spurious edge actions. */
    if (!st->initialized) {
        st->initialized = 1;
        st->prev_screen_off = screen_off;
        st->idle_miss_count = 0;
        st->grace_active = 0;
        if (screen_off == LIUQIN_SCREEN_ON && disp_state == LIUQIN_DISP_ON) {
            st->seen_display_on = 1;
        } else if (screen_off == LIUQIN_SCREEN_ON && disp_state == LIUQIN_DISP_UNKNOWN) {
            st->disp_unknowns++;
        }
        return actions;
    }

    if (screen_off == LIUQIN_SCREEN_OFF) {
        st->idle_miss_count = 0;
        st->grace_active = 0;
        if (st->prev_screen_off != LIUQIN_SCREEN_OFF) {
            st->edges_to_dark++;
            actions |= LIUQIN_ACT_DISPLAY_SLEEP_NOW;
            if (st->wake_activity_held) {
                actions |= LIUQIN_ACT_RELEASE_USER_ACTIVITY;
                st->wake_activity_held = 0;
            }
        }
        st->prev_screen_off = LIUQIN_SCREEN_OFF;
        return actions;
    }

    /* Hardware is lit (screen_off == 0). */
    if (st->prev_screen_off == LIUQIN_SCREEN_OFF) {
        st->edges_to_lit++;
        st->grace_active = 1;
        st->grace_start_ns = now_ns;
        st->idle_miss_count = 0;
        if (st->wake_activity_held) {
            actions |= LIUQIN_ACT_RELEASE_USER_ACTIVITY;
            st->wake_activity_held = 0;
        }
        actions |= LIUQIN_ACT_DECLARE_USER_ACTIVITY;
    }
    st->prev_screen_off = LIUQIN_SCREEN_ON;

    if (st->grace_active) {
        if (now_ns < st->grace_start_ns) {
            st->grace_start_ns = now_ns;
        } else if (now_ns - st->grace_start_ns >= LIUQIN_POWER_GRACE_NS) {
            st->grace_active = 0;
        }
    }

    if (disp_state == LIUQIN_DISP_ON) {
        st->seen_display_on = 1;
        st->idle_miss_count = 0;
    } else if (disp_state == LIUQIN_DISP_UNKNOWN) {
        /* Never treat powerd unavailability / query failure as natural display sleep. */
        st->disp_unknowns++;
        st->idle_miss_count = 0;
    } else if (disp_state == LIUQIN_DISP_OFF) {
        if (st->seen_display_on && !st->grace_active) {
            st->idle_miss_count++;
            if (st->idle_miss_count >= LIUQIN_POWER_IDLE_MISS_LIMIT) {
                st->natural_sleep_writes++;
                actions |= LIUQIN_ACT_WRITE_SCREEN_OFF_1;
                if (st->wake_activity_held) {
                    actions |= LIUQIN_ACT_RELEASE_USER_ACTIVITY;
                    st->wake_activity_held = 0;
                }
            }
        }
    }

    return actions;
}

#endif /* LIUQIN_POWER_SM_H */
