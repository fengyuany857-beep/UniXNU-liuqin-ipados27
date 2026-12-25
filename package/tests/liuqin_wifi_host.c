// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the service against a simulated en0 without a radio or root access.
// cc -Wall -Wextra -Werror -Ipackage package/tests/liuqin_wifi_host.c -o /tmp/wifi-test
#include <assert.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
static int fake_ioctl(int fd, unsigned long command, void *arg);
#define ioctl fake_ioctl
#define usleep(delay) ((void)(delay))
#define main service_main
#include "../../userspace/liuqin-wifi.c"
#undef main

static int result, state, scans, associations;
static bool wrong_peer, scanning;
static const uint8_t rsn[] = {
    48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
    1, 0, 0, 15, 172, 2, 0, 0
};

static int fake_ioctl(int fd, unsigned long command, void *arg)
{
    struct request *req = arg;
    assert(fd == 7 && !strcmp(req->interface, "en0"));
    if (command == WIFI_SET) {
        if (req->type == SCAN) {
            assert(!memcmp((uint8_t *)req->data + 20, "test", 4));
            scans++;
            scanning = true;
        } else {
            assert(req->type == ASSOCIATE && req->length == 656);
            struct assoc_parameters *net = &((struct assoc_request27 *)req->data)->network;
            assert(net->key_cipher == 10 && net->key_length == 8);
            assert(net->bssid[5] == 3);
            associations++;
            state = result == ASSOCIATED ? UP : IDLE;
        }
        return 0;
    }
    assert(command == WIFI_GET);
    switch (req->type) {
    case LIUQIN_SCAN_ENTRY: {
        if (scanning) {
            scanning = false;
            errno = EAGAIN;
            return -1;
        }
        if (req->value >= 4) {
            errno = ENOENT;
            return -1;
        }
        struct sheng_wifi_scan_result *ap = req->data;
        ap->version = 1;
        ap->ssid_length = 4;
        memcpy(ap->ssid, "test", 4);
        ap->bssid[5] = req->value;
        ap->rssi = -20;
        if (req->value == 0) return 0; // stronger open AP
        memcpy(ap->elements, rsn, sizeof(rsn));
        ap->elements_length = sizeof(rsn);
        if (req->value == 1) ap->elements[20] = 0x40; // PMF required
        else ap->rssi = req->value == 2 ? -75 : -50;
        break;
    }
    case STATE: req->value = state; break;
    case RESULT: req->value = result; break;
    case SSID:
        memcpy(req->data, "test", 4);
        req->length = 4;
        break;
    case AUTH_TYPE: ((uint32_t *)req->data)[2] = WPA2_PERSONAL; break;
    case BSSID:
        memset(req->data, 0, 6);
        ((uint8_t *)req->data)[5] = wrong_peer ? 2 : 3;
        break;
    default: abort();
    }
    return 0;
}

static void attempt(int outcome, int expected)
{
    char profile[] = "ssid=test\npsk=12345678\n";
    struct assoc_request27 assoc = {0};
    assert(!parse_profile(profile, strlen(profile), &assoc.network));
    state = IDLE;
    result = outcome;
    assert(join(7, &assoc) == expected);
    assert(!memcmp(assoc.network.key, (uint8_t[64]){0}, 64));
}

int main(void)
{
    struct assoc_parameters net = {0};
    char short_key[] = "ssid=test\npsk=short";
    char extra[] = "ssid=test\npsk=12345678\nextra";
    assert(parse_profile(short_key, strlen(short_key), &net) == EINVAL);
    assert(parse_profile(extra, strlen(extra), &net) == EINVAL);
    struct sheng_wifi_scan_result ap = {0};
    memcpy(ap.elements, rsn, sizeof(rsn));
    for (unsigned i = 0; i < sizeof(rsn); i++) {
        ap.elements_length = i;
        assert(!wpa2(&ap));
    }
    ap.elements_length = sizeof(rsn);
    assert(wpa2(&ap));
    ap.elements[8] = 255;
    assert(!wpa2(&ap));
    attempt(ASSOCIATED, 0);
    attempt(BAD_KEY, EACCES);
    attempt(0, ETIMEDOUT);
    wrong_peer = true;
    attempt(ASSOCIATED, ENOTCONN);
    assert(scans == 4 && associations == 4);
    return 0;
}
