// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS WPA2-Personal supplicant frontend. The shared ath11k station owns
// EAPOL, replay state and hardware key installation through nw_wifi_connect.
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>
#include "WifiAssociation.h"
#include "WifiScanResult.h"

#define PROFILE_CONF "/private/etc/liuqin-wifi.conf"
#define PROFILE_DATA_JOIN "/private/etc/liuqin-wifi-join.txt"
#define PROFILE_ADDON_JOIN "/private/var/ngpu/etc/wifi/join.txt"
#define WIFI_SET 0x802869c8UL
#define WIFI_GET 0xc02869c9UL

static const char *const PROFILE_PATHS[] = {
    PROFILE_CONF,
    PROFILE_DATA_JOIN,
    PROFILE_ADDON_JOIN,
};

enum { SSID = 1, AUTH_TYPE = 2, BSSID = 9, SCAN = 10, STATE = 13, ASSOCIATE = 20, RESULT = 21 };
enum { IDLE = 0, UP = 4, ASSOCIATED = 1, BAD_KEY = 21, WPA2_PERSONAL = 0x10 };

struct request {
    char interface[16];
    int32_t type, value;
    uint32_t length, reserved;
    void *data;
};
_Static_assert(sizeof(struct request) == 40 && offsetof(struct request, data) == 32, "Apple80211 request");
_Static_assert(sizeof(struct assoc_request27) == 656, "association request");
_Static_assert(sizeof(struct sheng_wifi_scan_result) == SHENG_WIFI_SCAN_RESULT_BYTES, "scan result");

static void clear_secret(void *buffer, size_t length)
{
    volatile uint8_t *p = buffer;
    while (length--) *p++ = 0;
}

static int parse_profile(char *text, size_t size, struct assoc_parameters *net)
{
    if (memchr(text, 0, size)) return EINVAL;
    while (size && (text[size - 1] == '\n' || text[size - 1] == '\r')) size--;
    text[size] = 0;
    char *separator = strchr(text, '\n');
    if (!separator) return EINVAL;
    *separator = 0;
    char *line1 = text;
    char *line2 = separator + 1;
    if (strchr(line2, '\n')) return EINVAL;
    size_t l1 = strlen(line1), l2 = strlen(line2);
    if (l1 && line1[l1 - 1] == '\r') line1[--l1] = 0;
    if (l2 && line2[l2 - 1] == '\r') line2[--l2] = 0;
    const char *ssid = line1;
    const char *key = line2;
    if (!strncmp(line1, "ssid=", 5) && !strncmp(line2, "psk=", 4)) {
        ssid = line1 + 5;
        key = line2 + 4;
    } else if (!strncmp(line1, "ssid=", 5) || !strncmp(line2, "psk=", 4)) {
        return EINVAL;
    }
    size_t name_len = strlen(ssid), key_len = strlen(key);
    if (!name_len || name_len > 32 || key_len < 8 || key_len > 63) return EINVAL;
    for (size_t i = 0; i < key_len; i++)
        if ((unsigned char)key[i] < 32 || (unsigned char)key[i] > 126) return EINVAL;
    net->ssid_length = name_len;
    memcpy(net->ssid, ssid, name_len);
    net->key_version = 1;
    net->key_cipher = 10; // WifiNet passphrase, never an open join
    net->key_length = key_len;
    memcpy(net->key, key, key_len);
    return 0;
}

static int load_profile_path(const char *path, struct assoc_parameters *net)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno;
    struct stat st;
    char text[160];
    int error = EACCES;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
        (st.st_mode & 07777) == 0600 && st.st_nlink == 1 &&
        st.st_size > 0 && st.st_size < (off_t)sizeof(text)) {
        ssize_t count = read(fd, text, sizeof(text));
        error = count == st.st_size ? parse_profile(text, (size_t)count, net) : EIO;
        clear_secret(text, sizeof(text));
    }
    close(fd);
    return error;
}

static int load_profile(struct assoc_parameters *net)
{
    int first_error = ENOENT;
    for (size_t i = 0; i < sizeof(PROFILE_PATHS) / sizeof(PROFILE_PATHS[0]); i++) {
        int error = load_profile_path(PROFILE_PATHS[i], net);
        if (error == 0) return 0;
        if (error != ENOENT && first_error == ENOENT) first_error = error;
    }
    return first_error;
}

static int query(int fd, int type)
{
    struct request req = {.interface = "en0", .type = type};
    return ioctl(fd, WIFI_GET, &req) == 0 ? req.value : -1;
}

// Bounded RSN suite lists. Only select a CCMP/PSK AP that permits non-PMF stations.
static bool suite(const uint8_t **cursor, const uint8_t *end, uint8_t kind)
{
    const uint8_t *p = *cursor;
    if (end - p < 2) return false;
    unsigned count = p[0] | p[1] << 8;
    p += 2;
    if (count > (size_t)(end - p) / 4) return false;
    bool found = false;
    for (unsigned i = 0; i < count; i++, p += 4)
        if (!memcmp(p, "\x00\x0f\xac", 3) && p[3] == kind) found = true;
    *cursor = p;
    return found;
}

static bool wpa2(const struct sheng_wifi_scan_result *ap)
{
    if (ap->elements_length > sizeof(ap->elements)) return false;
    const uint8_t *p = ap->elements, *end = p + ap->elements_length;
    while (end - p >= 2) {
        unsigned id = p[0], length = p[1];
        p += 2;
        if (end - p < length) return false;
        if (id == 48) {
            if (length < 6 || memcmp(p, "\x01\x00\x00\x0f\xac\x04", 6)) return false;
            end = p + length;
            p += 6;
            return suite(&p, end, 4) && suite(&p, end, 2) &&
                   (p == end || (end - p >= 2 && !(p[0] & 0x40)));
        }
        p += length;
    }
    return false;
}

static int scan(int fd, struct assoc_parameters *net)
{
    uint8_t scan_data[0x48] = {1};
    if (net) {
        memcpy(scan_data + 16, &net->ssid_length, 4);
        memcpy(scan_data + 20, net->ssid, net->ssid_length);
    }
    struct request start = {"en0", SCAN, 0, sizeof(scan_data), 0, scan_data};
    if (ioctl(fd, WIFI_SET, &start)) return errno;
    int best = -1000;
    unsigned waits = 0;
    for (int index = 0; index < 256; index++) {
        struct sheng_wifi_scan_result ap = {0};
        struct request entry = {"en0", LIUQIN_SCAN_ENTRY, index, sizeof(ap), 0, &ap};
        while (ioctl(fd, WIFI_GET, &entry)) {
            if (errno == ENOENT) return net && best == -1000 ? ENOENT : 0;
            if (errno == ESTALE) break;
            if (errno != EAGAIN) return errno;
            if (++waits > 150) return ETIMEDOUT;
            usleep(100000);
        }
        if (!ap.version || ap.ssid_length > sizeof(ap.ssid)) continue;
        if (!net) {
            printf("ch %3u  %4d dBm  %-4s  ", ap.ch.channel, ap.rssi, wpa2(&ap) ? "WPA2" : "-");
            for (unsigned i = 0; i < ap.ssid_length; i++)
                putchar(ap.ssid[i] < 32 || ap.ssid[i] == 127 ? '?' : ap.ssid[i]);
            putchar('\n');
        } else if (ap.ssid_length == net->ssid_length && !memcmp(ap.ssid, net->ssid, ap.ssid_length)
                   && ap.rssi > best && wpa2(&ap)) {
            memcpy(net->bssid, ap.bssid, 6);
            best = ap.rssi;
        }
    }
    return EOVERFLOW;
}

static bool authorized(int fd, const struct assoc_parameters *net)
{
    uint8_t ssid[32], bssid[6];
    uint32_t auth[4];
    struct request name = {"en0", SSID, 0, sizeof(ssid), 0, ssid};
    struct request peer = {"en0", BSSID, 0, sizeof(bssid), 0, bssid};
    struct request security = {"en0", AUTH_TYPE, 0, sizeof(auth), 0, auth};
    return query(fd, STATE) == UP && query(fd, RESULT) == ASSOCIATED &&
           !ioctl(fd, WIFI_GET, &security) && auth[2] == WPA2_PERSONAL &&
           !ioctl(fd, WIFI_GET, &name) && name.length == net->ssid_length &&
           !memcmp(ssid, net->ssid, name.length) && !ioctl(fd, WIFI_GET, &peer) &&
           !memcmp(bssid, net->bssid, sizeof(bssid));
}

static int join(int fd, struct assoc_request27 *assoc)
{
    int error = scan(fd, &assoc->network);
    if (error) return error;
    if (query(fd, STATE) != IDLE) return EBUSY;
    struct request req = {"en0", ASSOCIATE, 0, sizeof(*assoc), 0, assoc};
    if (ioctl(fd, WIFI_SET, &req)) return errno;
    clear_secret(assoc->network.key, sizeof(assoc->network.key));
    for (int i = 0; i < 150; i++) {
        usleep(100000);
        int result = query(fd, RESULT);
        if (result == BAD_KEY) return EACCES;
        if (result == ASSOCIATED) return authorized(fd, &assoc->network) ? 0 : ENOTCONN;
        if (result != 0) return ECONNREFUSED;
    }
    return ETIMEDOUT;
}

static bool ipconfig(bool start)
{
    pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) {
        int sink = open("/dev/null", O_WRONLY);
        if (sink < 0 || dup2(sink, STDOUT_FILENO) < 0) _exit(127);
        if (sink != STDOUT_FILENO) close(sink);
        if (start) execl("/usr/sbin/ipconfig", "ipconfig", "set", "en0", "DHCP", (char *)NULL);
        else execl("/usr/sbin/ipconfig", "ipconfig", "getpacket", "en0", (char *)NULL);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void maintain_link(int fd, const struct assoc_parameters *net)
{
    // Give configd the first chance to handle LINK_ON. Retry DHCP on an
    // authorized link without repeating the four-way handshake.
    bool leased = false;
    for (unsigned tick = 0; authorized(fd, net); tick++) {
        if (tick % 15 == 2) {
            if (ipconfig(false)) {
                if (!leased) syslog(LOG_NOTICE, "en0 DHCP lease received");
                leased = true;
            } else if (authorized(fd, net)) {
                leased = false;
                if (!ipconfig(true)) syslog(LOG_WARNING, "en0 DHCP request failed");
            }
        }
        sleep(2);
    }
}

int main(int argc, char **argv)
{
    bool list = argc == 2 && !strcmp(argv[1], "--scan");
    if (argc != 2 || (!list && strcmp(argv[1], "--daemon"))) return 2;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return 1;
    if (list) {
        int error = scan(fd, NULL);
        if (error) fprintf(stderr, "en0 scan: %s\n", strerror(error));
        return error ? 1 : 0;
    }
    openlog("liuqin-wifi", LOG_PID, LOG_DAEMON);
    for (;;) {
        struct assoc_request27 assoc = {.version = 1, .mode = 1, .auth_lower = 1, .auth_upper = WPA2_PERSONAL};
        int error = load_profile(&assoc.network);
        if (error == ENOENT) return 0;
        if (error) {
            syslog(LOG_ERR, "Invalid Wi-Fi profile or permissions");
            return 0;
        }
        if (query(fd, STATE) == IDLE) {
            error = join(fd, &assoc);
            if (!error) {
                syslog(LOG_NOTICE, "en0 WPA2 authorized");
                maintain_link(fd, &assoc.network);
            } else {
                syslog(LOG_WARNING, "en0 WPA2 join failed (%d)", error);
            }
        }
        clear_secret(&assoc, sizeof(assoc));
        sleep(error == EACCES ? 60 : 10);
    }
}
