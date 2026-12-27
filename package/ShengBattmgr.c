/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengBattmgr.h"

/* Battery properties as this board's firmware numbers them (one more after charge control limit max than the common list): status 0,
 * health 1, present 2, charge type 3, capacity 4 (hundredths of a percent), SOH 5, OCV 6, voltage now 7 (uV), voltage max 8, current
 * now 9 (uA), thermal level 10, its max 11, charge current 12 (uA), temperature 13 (hundredths of a degree), technology 14, charge
 * counter 15 (uAh), cycle count 16, full design 17 (uAh), full 18 (uAh), model 19 (a string), time to full 20 (s), time to empty 21 (s).
 * USB: online 0, voltage now 1 (uV), voltage max 2, current now 3 (uA), current max 4, input current limit 5, type 6, adapter type 7.
 * Board: battery authenticated 3, adapter type 7, PD adapter authenticated 0x18, input suspended 0x2a, adapter watts 0x33, the fuel
 * gauges 0x8a/0x8b and 0xa6/0xa7, second cell authenticated 0xa5. */
static const struct {uint8_t opcode, property, slow;} kFields[BmFields] = {
    [BmStatus] = {SHENG_BATTMGR_OP_BATTERY_GET, 0, 0},
    [BmPresent] = {SHENG_BATTMGR_OP_BATTERY_GET, 2, 0},
    [BmCapacity] = {SHENG_BATTMGR_OP_BATTERY_GET, 4, 0},
    [BmVoltage] = {SHENG_BATTMGR_OP_BATTERY_GET, 7, 0},
    [BmCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 9, 0},
    [BmTemperature] = {SHENG_BATTMGR_OP_BATTERY_GET, 13, 0},
    [BmCharge] = {SHENG_BATTMGR_OP_BATTERY_GET, 15, 0},
    [BmUsbOnline] = {SHENG_BATTMGR_OP_USB_GET, 0, 0},
    [BmUsbType] = {SHENG_BATTMGR_OP_USB_GET, 6, 0},
    [BmUsbVoltage] = {SHENG_BATTMGR_OP_USB_GET, 1, 0},
    [BmUsbCurrent] = {SHENG_BATTMGR_OP_USB_GET, 3, 0},
    [BmTimeToEmpty] = {SHENG_BATTMGR_OP_BATTERY_GET, 21, 0},
    [BmTimeToFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 20, 0},
    /* the fuel gauges: remaining and full charge of each (mAh) */
    [BmGauge1Remaining] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8a, 0},
    [BmGauge1Full] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8b, 0},
    [BmGauge2Remaining] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa6, 0},
    [BmGauge2Full] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa7, 0},
    [BmFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 18, 1},
    [BmDesign] = {SHENG_BATTMGR_OP_BATTERY_GET, 17, 1},
    [BmCycles] = {SHENG_BATTMGR_OP_BATTERY_GET, 16, 1},
    [BmUsbAdapter] = {SHENG_BATTMGR_OP_USB_GET, 7, 0},
    [BmUsbLimit] = {SHENG_BATTMGR_OP_USB_GET, 5, 0},
    [BmUsbMax] = {SHENG_BATTMGR_OP_USB_GET, 4, 0},
    [BmChargeType] = {SHENG_BATTMGR_OP_BATTERY_GET, 3, 0},
    [BmThermalLevel] = {SHENG_BATTMGR_OP_BATTERY_GET, 10, 0},
    [BmChargeCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 12, 0},
    [BmRealType] = {SHENG_BATTMGR_OP_BOARD_GET, 0x07, 0},
    [BmPowerMax] = {SHENG_BATTMGR_OP_BOARD_GET, 0x33, 0},
    [BmPdVerified] = {SHENG_BATTMGR_OP_BOARD_GET, 0x18, 0},
    [BmAuthentic] = {SHENG_BATTMGR_OP_BOARD_GET, 0x03, 1},
    [BmSlaveAuthentic] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa5, 1},
    [BmInputSuspend] = {SHENG_BATTMGR_OP_BOARD_GET, 0x2a, 0},
};
#define NO_CYCLE 0xff

static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void header(uint8_t *out, uint32_t opcode)
{
    put32(out, SHENG_BATTMGR_OWNER);
    put32(out + 4, SHENG_BATTMGR_TYPE_REQUEST);
    put32(out + 8, opcode);
}

void sheng_battmgr_init(ShengBattmgr *b)
{
    for (unsigned i = 0; i < sizeof *b; ++i) ((uint8_t *)b)[i] = 0;
    b->cursor = NO_CYCLE;
    b->last_timeout = -1;
    b->sdp_limit_ua = 900000;  /* a configured USB 3 port's 900 mA; the firmware's current limiting backs off if the port sags */
    b->limit_port = -1;
    b->keyboard_wanted = b->keyboard_acked = b->keyboard_in_flight = -1;
}

void sheng_battmgr_keyboard(ShengBattmgr *b, int attached)
{
    attached = attached != 0;
    if (b->keyboard_wanted == attached) return;
    b->keyboard_wanted = (int8_t)attached;
    b->keyboard_tries = 0;
    sheng_battmgr_refresh(b, 0);
}

uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES])
{
    header(out, SHENG_BATTMGR_OP_REQUEST_NOTIFICATION);
    put32(out + 12, 0);    /* battery 0 */
    put32(out + 16, 0);    /* power state */
    put32(out + 20, 1);    /* low capacity notification threshold, percent */
    put32(out + 24, 100);  /* high */
    return SHENG_BATTMGR_ENABLE_BYTES;
}

static void skip_to_wanted(ShengBattmgr *b)
{
    while (b->cursor < BmFields && kFields[b->cursor].slow && !b->slow_due) b->cursor++;
}

static void advance(ShengBattmgr *b)
{
    b->in_flight = 0;
    b->cursor++;
    skip_to_wanted(b);
}

void sheng_battmgr_refresh(ShengBattmgr *b, int slow)
{
    if (b->cursor != NO_CYCLE) {b->refresh_wanted = 1 + (slow != 0); return;}
    b->keyboard_tries = 0;  /* periodic cycles retry an unacknowledged state, at most three sends per cycle */
    b->slow_due = slow || !(b->valid & (1u << BmFull));
    b->cursor = 0;
    b->in_flight = 0;
    skip_to_wanted(b);
}

uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES])
{
    if (b->in_flight || b->limit_in_flight || b->keyboard_in_flight >= 0) return 0;
    if (b->keyboard_wanted >= 0 && b->keyboard_wanted != b->keyboard_acked && b->keyboard_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BOARD_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_KEYBOARD_PLUGIN);
        put32(out + 20, (uint32_t)b->keyboard_wanted);
        b->keyboard_in_flight = b->keyboard_wanted;
        b->keyboard_acked = -1;  /* after a timeout the firmware may still have applied this write */
        b->keyboard_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->limit_due) {
        header(out, SHENG_BATTMGR_OP_USB_SET);
        put32(out + 12, 0);
        put32(out + 16, 5);  /* input current limit */
        put32(out + 20, b->limit_due);
        b->limit_in_flight = b->limit_due;
        b->limit_due = 0;
        b->limit_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields) return 0;
    header(out, kFields[b->cursor].opcode);
    put32(out + 12, 0);
    put32(out + 16, kFields[b->cursor].property);
    put32(out + 20, 0);
    b->in_flight = 1;
    return SHENG_BATTMGR_REQUEST_BYTES;
}

/* The input current limit a port type gets from the host side: a standard port (SDP 1) the configured value, a charging downstream port
 * (CDP 3) its 1.5 A; others (dedicated chargers, Type-C current, PD contracts) are the firmware's own. */
static uint32_t wanted_limit(const ShengBattmgr *b, int port)
{
    return port == 1 ? b->sdp_limit_ua : port == 3 ? 1500000u : 0u;
}

/* After a cycle: a set is due when the port wants a higher limit than the firmware reports, at most three tries per port type. */
static void check_limit(ShengBattmgr *b)
{
    const int port = (b->valid >> BmUsbAdapter) & 1 ? b->value[BmUsbAdapter] : (b->valid >> BmUsbType) & 1 ? b->value[BmUsbType] : 0;
    if (port != b->limit_port) {b->limit_port = port; b->limit_tries = 0;}
    const uint32_t want = wanted_limit(b, port);
    if (!want || b->limit_tries >= 3) return;
    if ((b->valid >> BmUsbLimit) & 1 && b->value[BmUsbLimit] >= (int32_t)want - 100000) return;  /* 100 mA under it: input limiting */
    b->limit_due = want;
}

/* Ends the cycle when the cursor ran past the last field; starts the remembered one. Returns 1 when a cycle ended. */
static int finish(ShengBattmgr *b)
{
    if (b->cursor == NO_CYCLE || b->cursor < BmFields) return 0;
    b->cursor = NO_CYCLE;
    b->cycles_done++;
    check_limit(b);
    if (b->refresh_wanted) {
        const int slow = b->refresh_wanted == 2;
        b->refresh_wanted = 0;
        sheng_battmgr_refresh(b, slow);
    }
    return 1;
}

void sheng_battmgr_timeout(ShengBattmgr *b)
{
    if (b->keyboard_in_flight >= 0) {b->keyboard_in_flight = -1; b->keyboard_result = -60; b->timeouts++; return;}
    if (b->limit_in_flight) {b->limit_in_flight = 0; b->limit_result = -60; b->timeouts++; return;}
    if (b->cursor == NO_CYCLE || !b->in_flight) return;
    b->timeouts++;
    b->last_timeout = b->cursor;
    b->valid &= ~(1u << b->cursor);
    advance(b);
    finish(b);
}

int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length)
{
    if (length < 12 || le32(data) != SHENG_BATTMGR_OWNER) {b->ignored++; return BmIgnored;}
    const uint32_t type = le32(data + 4), opcode = le32(data + 8);
    if (opcode == SHENG_BATTMGR_OP_NOTIFICATION) {
        b->notifications++;
        sheng_battmgr_refresh(b, 0);
        return BmNotified;
    }
    if (type != SHENG_BATTMGR_TYPE_REQUEST) {b->ignored++; return BmIgnored;}
    if (opcode == SHENG_BATTMGR_OP_REQUEST_NOTIFICATION) {b->enabled = 1; return BmEnabled;}
    if (opcode == SHENG_BATTMGR_OP_BOARD_SET) {
        if (b->keyboard_in_flight < 0 || length < 24 || le32(data + 12) != SHENG_BATTMGR_KEYBOARD_PLUGIN) {
            b->ignored++; return BmIgnored;
        }
        b->keyboard_result = (int32_t)le32(data + 20);
        if (!b->keyboard_result) {
            b->keyboard_acked = b->keyboard_in_flight;
            b->keyboard_sets++;
            sheng_battmgr_refresh(b, 0);
        } else b->errors++;
        b->keyboard_in_flight = -1;
        return BmAnswer;
    }
    if (opcode == SHENG_BATTMGR_OP_USB_SET) {
        if (!b->limit_in_flight || length < 24 || le32(data + 12) != 5) {b->ignored++; return BmIgnored;}
        b->limit_result = (int32_t)le32(data + 20);
        if (!b->limit_result) b->limit_sets++;
        b->limit_in_flight = 0;
        sheng_battmgr_refresh(b, 0);  /* read the limit back */
        return BmAnswer;
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields || !b->in_flight || length < 24) {b->ignored++; return BmIgnored;}
    const uint32_t property = le32(data + 12), value = le32(data + 16), result = le32(data + 20);
    if (opcode != kFields[b->cursor].opcode || property != kFields[b->cursor].property) {b->ignored++; return BmIgnored;}
    b->responses++;
    if (result) {
        b->errors++;
        b->valid &= ~(1u << b->cursor);
    } else {
        b->value[b->cursor] = (int32_t)value;
        b->valid |= 1u << b->cursor;
        b->charge_known |= (1u << b->cursor) & ((1u << BmStatus) | (1u << BmUsbOnline));
    }
    advance(b);
    return finish(b) ? BmCycleDone : BmAnswer;
}

/* POWER_SUPPLY_USB_TYPE (unknown 0, SDP 1, DCP 2, CDP 3, ACA 4, C 5, PD 6, PD_DRP 7, PD_PPS 8) to the kIOPSFamilyCode values (the
 * USB family's error space, 0xe0004000 + n: host 0, dedicated charging port 4, downstream charging port 5, unknown 7, Type-C 9, PD 10). */
static uint32_t family(int type)
{
    switch (type) {
    case 1: return 0xe0004000u;
    case 2: return 0xe0004004u;
    case 3: return 0xe0004005u;
    case 5: return 0xe0004009u;
    case 6: case 7: case 8: return 0xe000400au;
    default: return 0xe0004007u;
    }
}

void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s)
{
#define HAS(f) (((b->valid | b->charge_known) >> (f)) & 1u)
#define V(f) (b->value[(f)])
    const int status = HAS(BmStatus) ? V(BmStatus) : 0;  /* POWER_SUPPLY_STATUS: 1 charging, 2 discharging, 3 not charging, 4 full */
    s->external_known = HAS(BmUsbOnline);
    s->status_known = HAS(BmStatus);
    s->external = HAS(BmUsbOnline) && V(BmUsbOnline) != 0;
    /* liuqin uses standard PMIC GLINK BmCapacity (hundredths of a percent, 0..10000);
     * fall back to sheng's dual-cell board fuel gauges only when all four readings are
     * present, non-negative, positive full, and within [0, full] (no signed->unsigned wrap). */
    const int gauges_present = HAS(BmGauge1Remaining) && HAS(BmGauge1Full) &&
                               HAS(BmGauge2Remaining) && HAS(BmGauge2Full);
    const int32_t g1r = V(BmGauge1Remaining), g1f = V(BmGauge1Full);
    const int32_t g2r = V(BmGauge2Remaining), g2f = V(BmGauge2Full);
    const int gauges_ok = gauges_present && g1r >= 0 && g1f > 0 && g2r >= 0 && g2f > 0 &&
                          g1r <= g1f && g2r <= g2f;
    const int64_t remaining = gauges_ok ? (int64_t)g1r + (int64_t)g2r : 0;
    const int64_t full = gauges_ok ? (int64_t)g1f + (int64_t)g2f : 0;
    const int cap_ok = HAS(BmCapacity) && V(BmCapacity) >= 0 && V(BmCapacity) <= 10000;
    s->charge_known = cap_ok || gauges_ok;
    int percent = cap_ok ? (V(BmCapacity) + 50) / 100
                         : (gauges_ok ? (int)((remaining * 100 + full / 2) / full) : 0);
    s->percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    s->present = HAS(BmPresent) ? V(BmPresent) != 0 : s->charge_known;
    s->charging = s->external && status == 1;
    /* Current explicit CHARGING (1) or DISCHARGING (2) always clears fully_charged even when percent rounds to 100. */
    s->fully_charged = s->external && (status == 4 || (status != 1 && status != 2 && s->charge_known && s->percent == 100));
    s->critical = s->present && s->charge_known && s->external_known && !s->external && s->percent <= 2;
    s->voltage_mv = HAS(BmVoltage) ? V(BmVoltage) / 1000 : 0;
    s->current_ma = HAS(BmCurrent) ? -V(BmCurrent) / 1000 : 0;
    /* -40 to 90 C; the firmware answers a fixed out-of-range value when it has no reading */
    s->temperature_valid = HAS(BmTemperature) && V(BmTemperature) >= -4000 && V(BmTemperature) <= 9000;
    s->temperature = s->temperature_valid ? V(BmTemperature) : 0;
    s->raw_mah = HAS(BmCharge) ? V(BmCharge) / 1000 : 0;
    s->full_mah = HAS(BmFull) ? V(BmFull) / 1000 : 0;
    s->design_mah = HAS(BmDesign) ? V(BmDesign) / 1000 : 0;
    s->cycles = HAS(BmCycles) ? V(BmCycles) : 0;
    /* The gauge reports times in seconds, and a negative, 0xffff (65535 s unknown sentinel), or huge value when it has none. */
    s->time_to_empty_min = HAS(BmTimeToEmpty) && V(BmTimeToEmpty) > 0 && V(BmTimeToEmpty) != 0xffff && V(BmTimeToEmpty) < 100 * 3600 ? V(BmTimeToEmpty) / 60 : -1;
    s->time_to_full_min = HAS(BmTimeToFull) && V(BmTimeToFull) > 0 && V(BmTimeToFull) != 0xffff && V(BmTimeToFull) < 100 * 3600 ? V(BmTimeToFull) / 60 : -1;
    if (s->external) {
        const int adapter = HAS(BmUsbAdapter) && V(BmUsbAdapter) > 0 ? V(BmUsbAdapter) : HAS(BmUsbType) ? V(BmUsbType) : 0;
        s->adapter_family = family(adapter);
        s->adapter_mv = HAS(BmUsbVoltage) ? V(BmUsbVoltage) / 1000 : 0;
        s->adapter_ma = HAS(BmUsbMax) && V(BmUsbMax) > 0 ? V(BmUsbMax) / 1000 : HAS(BmUsbCurrent) ? V(BmUsbCurrent) / 1000 : 0;
        if (s->adapter_mv < 0) s->adapter_mv = 0;
        if (s->adapter_ma < 0) s->adapter_ma = -s->adapter_ma;
        s->adapter_watts = HAS(BmPowerMax) && V(BmPowerMax) > 0 ? V(BmPowerMax) :
            (int)(((int64_t)s->adapter_mv * s->adapter_ma + 500000) / 1000000);
    } else {
        s->adapter_family = 0;
        s->adapter_mv = s->adapter_ma = s->adapter_watts = 0;
    }
#undef HAS
#undef V
}

void sheng_battmgr_plan_publish(const ShengBattmgr *b, const ShengBatterySnapshot *s,
                                ShengBatteryPublishState *st, ShengBatteryPublishPlan *p)
{
    const int present_valid = (int)((b->valid >> BmPresent) & 1u);
    const int ext_fresh = (int)((b->valid >> BmUsbOnline) & 1u);
    const int status_fresh = (int)((b->valid >> BmStatus) & 1u);
    const int cur_status = s->status_known ? b->value[BmStatus] : 0;
    const int effective_present = present_valid ? s->present : (s->charge_known ? s->present : st->last_trusted_present);
    static const ShengBatteryPublishPlan zero_plan = {0};
    *p = zero_plan;

    /* Rule 1 (B1.3): Confirmed USB offline ALWAYS invalidates the charging session FIRST,
     * taking strict priority over any fresh BmStatus polled earlier in the same cycle. */
    if (s->external_known && !s->external) {
        st->status_session_invalid = 1;
        st->ext_session_established = 0;
        st->status_cached = 0;
        st->has_trusted_fully_charged = 0;
        st->last_trusted_fully_charged = 0;

        p->set_external = 1;
        p->external_val = 0;
        p->set_charging = 1;
        p->charging_val = 0;
        p->set_fully_charged = 1;
        p->fully_charged_val = 0;
        p->effective_external = 0;
        p->effective_charging = 0;
        p->effective_fully_charged = 0;
        p->external_state = ext_fresh ? SHENG_STATUS_FRESH : SHENG_STATUS_CACHED;
        /* Only a fresh non-charging/non-full status is consistent with offline;
         * a pre-unplug CHARGING/FULL status was invalidated by USB=0. */
        p->status_state = (status_fresh && cur_status != 1 && cur_status != 4)
                          ? SHENG_STATUS_FRESH : SHENG_STATUS_UNKNOWN;
        p->full_state = p->external_state;
    } else if (s->external_known && s->external) {
        p->set_external = 1;
        p->external_val = 1;
        p->effective_external = 1;
        p->external_state = ext_fresh ? SHENG_STATUS_FRESH : SHENG_STATUS_CACHED;

        /* Rule 2 (B1.3): BmStatus (field 0) is polled BEFORE BmUsbOnline (field 7).
         * On a 0->1 replug cycle (!ext_session_established), even a fresh BmStatus in that
         * same cycle cannot be attributed to the newly attached external power session.
         * Only once external power was already confirmed (or on initial AC boot with fresh
         * BmUsbOnline + BmStatus before any offline cycle) can BmStatus validate the session. */
        int status_usable = 0;
        if (!st->published && !st->status_session_invalid && ext_fresh && status_fresh) {
            st->ext_session_established = 1;
            st->status_cached = 0;
            status_usable = 1;
            p->status_state = SHENG_STATUS_FRESH;
        } else if (st->ext_session_established) {
            if (status_fresh) {
                st->status_session_invalid = 0;
                st->status_cached = 0;
                status_usable = 1;
                p->status_state = SHENG_STATUS_FRESH;
            } else if (s->status_known && !st->status_session_invalid) {
                st->status_cached = 1;
                status_usable = 1;
                p->status_state = SHENG_STATUS_CACHED;
            } else {
                st->status_cached = 0;
                status_usable = 0;
                p->status_state = SHENG_STATUS_UNKNOWN;
            }
        } else {
            /* 0->1 replug cycle: establish external session only when current-cycle USB is confirmed,
             * and keep charging status unconfirmed until a subsequent cycle's fresh BmStatus arrives. */
            if (ext_fresh) st->ext_session_established = 1;
            st->status_session_invalid = 1;
            st->status_cached = 0;
            status_usable = 0;
            p->status_state = SHENG_STATUS_UNKNOWN;
        }

        if (status_usable) {
            const int combined_source = (p->status_state < p->external_state)
                                        ? p->status_state : p->external_state;
            p->set_charging = 1;
            p->charging_val = (cur_status == 1) ? 1 : 0;
            p->effective_charging = p->charging_val;
            /* Current CHARGING (1) or DISCHARGING (2) always clears FullyCharged even at 100%;
             * FULL (4) sets it; NOT_CHARGING (3) uses charge_known (100% -> 1, else 0) when valid,
             * or retains the same-session trusted FullyCharged value (synchronized on both IOKit
             * and diagnostics, marked CACHED) when capacity is transiently missing. */
            if (cur_status == 1 || cur_status == 2) {
                p->set_fully_charged = 1;
                p->fully_charged_val = 0;
                p->effective_fully_charged = 0;
                p->full_state = combined_source;
                st->has_trusted_fully_charged = 1;
                st->last_trusted_fully_charged = 0;
            } else if (cur_status == 4) {
                p->set_fully_charged = 1;
                p->fully_charged_val = 1;
                p->effective_fully_charged = 1;
                p->full_state = combined_source;
                st->has_trusted_fully_charged = 1;
                st->last_trusted_fully_charged = 1;
            } else if (s->charge_known) {
                const int is_full = (s->percent == 100) ? 1 : 0;
                p->set_fully_charged = 1;
                p->fully_charged_val = is_full;
                p->effective_fully_charged = is_full;
                p->full_state = combined_source;
                st->has_trusted_fully_charged = 1;
                st->last_trusted_fully_charged = is_full;
            } else if (st->has_trusted_fully_charged) {
                p->set_fully_charged = 0;
                p->effective_fully_charged = st->last_trusted_fully_charged;
                p->full_state = SHENG_STATUS_CACHED;
            } else {
                p->set_fully_charged = 1;
                p->fully_charged_val = 0;
                p->effective_fully_charged = 0;
                p->full_state = SHENG_STATUS_UNKNOWN;
            }
        } else {
            p->set_charging = 1;
            p->charging_val = 0;
            p->set_fully_charged = 1;
            p->fully_charged_val = 0;
            p->effective_charging = 0;
            p->effective_fully_charged = 0;
            p->full_state = SHENG_STATUS_UNKNOWN;
            st->has_trusted_fully_charged = 0;
            st->last_trusted_fully_charged = 0;
        }
    } else {
        p->external_state = SHENG_STATUS_UNKNOWN;
        p->status_state = SHENG_STATUS_UNKNOWN;
        p->full_state = SHENG_STATUS_UNKNOWN;
    }

    /* Remaining time: report time_to_full only while charging, time_to_empty only when offline
     * or explicitly DISCHARGING on external power, and 0xffff (unknown) whenever activity is
     * unknown or neither charging nor discharging (NOT_CHARGING / FULL). */
    if (p->effective_charging) {
        p->time_remaining_min = (s->time_to_full_min >= 0) ? s->time_to_full_min : 0xffff;
    } else if ((s->external_known && !s->external) ||
               (p->effective_external && p->status_state != SHENG_STATUS_UNKNOWN && cur_status == 2)) {
        p->time_remaining_min = (s->time_to_empty_min >= 0) ? s->time_to_empty_min : 0xffff;
    } else {
        p->time_remaining_min = 0xffff;
    }

    p->effective_present = effective_present;

    if (s->charge_known) {
        p->set_present = 1;
        p->present_val = s->present;
        p->set_capacity = 1;
        p->capacity_val = s->percent;
        p->set_critical = 1;
        p->critical_val = s->critical;
        p->set_capacity_stale = 1;
        p->capacity_stale_val = 0;
        p->reported_percent = s->percent;

        st->has_trusted_charge = 1;
        st->last_trusted_percent = s->percent;
        st->last_trusted_low_battery = (s->percent <= 2);
        st->last_trusted_present = s->present;
        st->charge_stale = 0;
        if (!st->published) {
            st->published = 1;
            p->register_service = 1;
        }
        p->call_update_status = 1;
        return;
    }

    /* Capacity unknown: only update BatteryInstalled if BmPresent itself was explicitly read. */
    if (present_valid) {
        p->set_present = 1;
        p->present_val = s->present;
        st->last_trusted_present = s->present;
    }
    if (!st->published) {
        p->reported_percent = 0;
        return;
    }

    /* Post-publish capacity loss: retain last trusted percent & low-battery fact, mark stale,
     * and derive critical from (last_trusted_low_battery && current external power state) without
     * mutating last_trusted_low_battery or fabricating low battery from unknown capacity. */
    st->charge_stale = 1;
    p->set_capacity_stale = 1;
    p->capacity_stale_val = 1;
    p->reported_percent = st->has_trusted_charge ? st->last_trusted_percent : 0;
    if (st->has_trusted_charge && st->last_trusted_low_battery && s->external_known) {
        p->set_critical = 1;
        p->critical_val = (!s->external && effective_present) ? 1 : 0;
    }
    p->call_update_status = 1;
}
