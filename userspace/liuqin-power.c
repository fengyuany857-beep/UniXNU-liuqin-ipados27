// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS bidirectional screen-sleep coordinator (org.unixnu.liuqin.power).
// Steady-state zero-fork: polls kern.liuqin_screen_off via sysctlbyname and powerd display
// assertion via IOPMCopyAssertionsByProcess on a monotonic CLOCK_UPTIME_RAW cadence; wakes via
// IOPMAssertionDeclareUserActivity + bounded release; invokes /usr/bin/pmset displaysleepnow
// strictly on 0->1 hardware screen-off edge transitions.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>

#include "liuqin-power-sm.h"

#define SYSCTL_SCREEN_OFF      "kern.liuqin_screen_off"
#define DISPLAY_ON_NEEDLE      "Prevent sleep while display is on"
#define POWERD_PROC_NAME       "powerd"
#define DISPLAY_ASSERT_TYPE    "PreventUserIdleSystemSleep"
#define PMSET_PATH             "/usr/bin/pmset"
#define MAX_ASSERTIONS         64

extern char **environ;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_UPTIME_RAW, &ts) != 0) {
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    }
    return (uint64_t)ts.tv_sec * LIUQIN_POWER_NS_PER_SEC + (uint64_t)ts.tv_nsec;
}

static int read_screen_off(void)
{
    int val = 0;
    size_t sz = sizeof(val);
    if (sysctlbyname(SYSCTL_SCREEN_OFF, &val, &sz, NULL, 0) != 0 || sz != sizeof(val)) {
        return LIUQIN_SCREEN_READ_ERR;
    }
    return val ? LIUQIN_SCREEN_OFF : LIUQIN_SCREEN_ON;
}

static int write_screen_off_1(void)
{
    int val = 1;
    return sysctlbyname(SYSCTL_SCREEN_OFF, NULL, NULL, &val, sizeof(val)) == 0 ? 1 : 0;
}

static void copy_cf_str(CFTypeRef ref, char *buf, size_t cap)
{
    if (!cap) return;
    buf[0] = '\0';
    if (!ref || CFGetTypeID(ref) != CFStringGetTypeID()) return;
    CFStringGetCString((CFStringRef)ref, buf, (CFIndex)cap, kCFStringEncodingUTF8);
}

/* Query powerd's live assertion table directly over IOKit/MIG (zero child processes).
 * Distinguishes IPC/service failure and unobservable display state (LIUQIN_DISP_UNKNOWN)
 * from a positively observed dark display (LIUQIN_DISP_OFF) or a lit display
 * (LIUQIN_DISP_ON). A successful query only proves the IPC round-trip; an empty table,
 * a table without any recognizable powerd record, or malformed entries are UNKNOWN, never OFF. */
static int query_display_state(void)
{
    CFDictionaryRef by_proc = NULL;
    IOReturn kr = IOPMCopyAssertionsByProcess(&by_proc);
    if (kr != kIOReturnSuccess || by_proc == NULL) {
        if (by_proc) CFRelease(by_proc);
        return LIUQIN_DISP_UNKNOWN;
    }
    if (CFGetTypeID(by_proc) != CFDictionaryGetTypeID()) {
        CFRelease(by_proc);
        return LIUQIN_DISP_UNKNOWN;
    }

    /* Extract every assertion record we can read, then hand the flat set to the shared
     * classifier (userspace/liuqin-power-sm.h) so its mapping is host-testable. */
    LiuqinPowerAssertion records[MAX_ASSERTIONS];
    size_t n = 0;

    CFIndex proc_count = CFDictionaryGetCount(by_proc);
    if (proc_count > 0) {
        const void **vals = (const void **)calloc((size_t)proc_count, sizeof(void *));
        if (!vals) {
            CFRelease(by_proc);
            return LIUQIN_DISP_UNKNOWN;
        }
        CFDictionaryGetKeysAndValues(by_proc, NULL, vals);
        for (CFIndex i = 0; i < proc_count && n < MAX_ASSERTIONS; ++i) {
            CFTypeRef entry = vals[i];
            if (!entry || CFGetTypeID(entry) != CFArrayGetTypeID()) continue;
            CFArrayRef arr = (CFArrayRef)entry;
            CFIndex m = CFArrayGetCount(arr);
            for (CFIndex j = 0; j < m && n < MAX_ASSERTIONS; ++j) {
                CFTypeRef item = CFArrayGetValueAtIndex(arr, j);
                if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
                CFDictionaryRef d = (CFDictionaryRef)item;
                copy_cf_str(CFDictionaryGetValue(d, CFSTR("Process Name")), records[n].proc, sizeof(records[n].proc));
                copy_cf_str(CFDictionaryGetValue(d, kIOPMAssertionTypeKey), records[n].type, sizeof(records[n].type));
                copy_cf_str(CFDictionaryGetValue(d, kIOPMAssertionNameKey), records[n].name, sizeof(records[n].name));
                ++n;
            }
        }
        free(vals);
    }

    CFRelease(by_proc);
    return liuqin_power_classify_display(records, n, POWERD_PROC_NAME, DISPLAY_ASSERT_TYPE, DISPLAY_ON_NEEDLE);
}

static void release_wake_activity(IOPMAssertionID *aid)
{
    if (*aid != kIOPMNullAssertionID) {
        (void)IOPMAssertionRelease(*aid);
        *aid = kIOPMNullAssertionID;
    }
}

static int declare_wake_activity(IOPMAssertionID *aid)
{
    release_wake_activity(aid);
    IOPMAssertionID new_id = kIOPMNullAssertionID;
    IOReturn kr = IOPMAssertionDeclareUserActivity(
        CFSTR("org.unixnu.liuqin.power.wake"),
        kIOPMUserActiveLocal,
        &new_id);
    if (kr == kIOReturnSuccess && new_id != kIOPMNullAssertionID) {
        *aid = new_id;
        return 1;
    }
    return 0;
}

/* Strictly edge-only helper (0->1 hardware dark transition) until direct display-sleep API equivalence
 * is verified separately. Never called in steady-state lit or steady-state dark loops. The single
 * in-flight child is tracked in g_edge_child: the main loop reaps it non-blocking, and a wake (1->0) or
 * daemon exit cancels it so a slow pmset cannot send a late displaysleepnow after the user has woken. */
static pid_t g_edge_child = -1;

static void run_display_sleep_now_edge(void)
{
    if (g_edge_child > 0) return; /* never overlap helpers */

    char *argv[] = { (char *)"pmset", (char *)"displaysleepnow", NULL };
    posix_spawn_file_actions_t fa;
    bool fa_ready = false;
    if (posix_spawn_file_actions_init(&fa) == 0) {
        if (posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
            posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
            posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0) == 0) {
            fa_ready = true;
        } else {
            posix_spawn_file_actions_destroy(&fa);
        }
    }

    pid_t pid = -1;
    int rc = posix_spawn(&pid, PMSET_PATH, fa_ready ? &fa : NULL, NULL, argv, environ);
    if (fa_ready) {
        posix_spawn_file_actions_destroy(&fa);
    }
    if (rc != 0 || pid <= 0) return;
    g_edge_child = pid; /* non-blocking: reaped by reap_edge_child() on a later round */
}

/* Reap the single tracked helper if it has exited; never blocks the main loop. */
static void reap_edge_child(void)
{
    if (g_edge_child <= 0) return;
    int status = 0;
    pid_t r = waitpid(g_edge_child, &status, WNOHANG);
    if (r == g_edge_child || (r < 0 && errno != EINTR)) {
        g_edge_child = -1;
    }
}

/* Cancel the in-flight helper and reap it. Used on wake (1->0) and daemon exit so an expired
 * dark edge cannot fire a late pmset displaysleepnow after the display is back on. */
static void cancel_edge_child(void)
{
    if (g_edge_child <= 0) return;
    (void)kill(g_edge_child, SIGTERM);
    int status = 0;
    for (int i = 0; i < 20; ++i) { /* up to ~1 s grace for the child to exit */
        pid_t r = waitpid(g_edge_child, &status, WNOHANG);
        if (r == g_edge_child || (r < 0 && errno != EINTR)) break;
        struct timespec step = { .tv_sec = 0, .tv_nsec = 50000000L };
        nanosleep(&step, NULL);
    }
    if (g_edge_child > 0) {
        (void)kill(g_edge_child, SIGKILL);
        (void)waitpid(g_edge_child, &status, 0);
    }
    g_edge_child = -1;
}

static void sleep_monotonic_1s(void)
{
    struct timespec req = { .tv_sec = 1, .tv_nsec = 0 };
    struct timespec rem = { 0, 0 };
    while (!g_stop && nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--status-once") == 0) {
        int scr = read_screen_off();
        int disp = query_display_state();
        printf("screen_off=%d disp_state=%d uptime_ns=%llu\n",
               scr, disp, (unsigned long long)monotonic_now_ns());
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    LiuqinPowerState st;
    liuqin_power_init(&st);
    IOPMAssertionID wake_aid = kIOPMNullAssertionID;

    while (!g_stop) {
        uint64_t now_ns = monotonic_now_ns();
        int scr = read_screen_off();
        int disp = (scr == LIUQIN_SCREEN_ON) ? query_display_state() : LIUQIN_DISP_UNKNOWN;
        uint32_t actions = liuqin_power_step(&st, now_ns, scr, disp);

        /* A wake (1->0) cancels any still-running dark-edge helper first, so a slow
         * pmset cannot re-sleep the display after the user has woken. */
        if (actions & LIUQIN_ACT_DECLARE_USER_ACTIVITY) {
            cancel_edge_child();
            int ok = declare_wake_activity(&wake_aid);
            liuqin_power_note_activity_result(&st, monotonic_now_ns(), ok);
        }
        if (actions & LIUQIN_ACT_RELEASE_USER_ACTIVITY) {
            release_wake_activity(&wake_aid);
        }
        if (actions & LIUQIN_ACT_DISPLAY_SLEEP_NOW) {
            run_display_sleep_now_edge();
        }
        if (actions & LIUQIN_ACT_WRITE_SCREEN_OFF_1) {
            int ok = write_screen_off_1();
            liuqin_power_note_write_result(&st, ok);
        }

        reap_edge_child();
        sleep_monotonic_1s();
    }

    cancel_edge_child();
    release_wake_activity(&wake_aid);
    return 0;
}
