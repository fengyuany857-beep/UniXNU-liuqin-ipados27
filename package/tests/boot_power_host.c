// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum {
  kPEHaltCPU, kPERestartCPU, kPEHangCPU, kPEUPSDelayHaltCPU,
  kPEPanicRestartCPU, kPEPanicSync, kPEPagingOff, kPEPanicBegin,
  kPEPanicEnd, kPEPanicRestartCPUNoCallouts, kPEPanicDiagnosticsDone,
  kPEPanicDiagnosticsInProgress
};
#include "../BootPower.h"
static unsigned calls;
static uint32_t last;
static int invoke(uint32_t fid) { ++calls; last = fid; return -7; }

/* ---- A1: panic-log flush policy and synthetic notification sequences ----------------------------------------
 * The production handler is NativeLegacyDisplay-independent: BootReset.c platform_halt_restart() asks
 * BootPower.h boot_power_panic_flush(type) and then calls BootLog.c boot_log_panic_flush(). BootLog.c and
 * NativeUfs.cpp include kernel headers and cannot be compiled on the host, so this harness mirrors their guard
 * order and side effects (BootLog.c:729-744; NativeUfs.cpp:2079-2083) and drives it with sequences taken from
 * XNU 12377.121.6 osfmk/kern/debug.c debugger_collect_diagnostics(). */

struct HostPanicLog {
  int panicked;          /* BootLog.c:160 boot_log_panicked */
  int live;              /* boot_log_live != NULL (writer published its header) */
  int panic_buffer;      /* boot_log_panic_buffer != NULL */
  int region_open;       /* NativeUfs.cpp:1982 gLogRegionBlocks != 0 */
  int write_fail;        /* simulate an UFS write/sync error */
  unsigned panic_checks; /* native_ufs_log_panic() invocations */
  unsigned writes;
  int last_rel;
  unsigned syncs;
  unsigned rounds;
  int state;
};

static int host_ufs_log_panic(struct HostPanicLog *l) { ++l->panic_checks; return l->region_open ? 1 : 0; }
static int host_ufs_log_write(struct HostPanicLog *l, int rel) { ++l->writes; l->last_rel = rel; return l->write_fail ? 0 : 1; }
static int host_ufs_log_sync(struct HostPanicLog *l) { ++l->syncs; return l->write_fail ? 0 : 1; }

static void host_boot_log_panic_flush(struct HostPanicLog *l)
{
  if (l->panicked) return; /* BootLog.c:731 __atomic_exchange_n(&boot_log_panicked, 1, ...) */
  l->panicked = 1;
  if (!l->live || !l->panic_buffer || !host_ufs_log_panic(l)) return; /* BootLog.c:733 */
  host_ufs_log_write(l, 1); /* LogMsgFirst = 1: message buffer first */
  host_ufs_log_write(l, 0); /* header block at relative block 0 */
  host_ufs_log_sync(l);
  l->rounds++;
  l->state = 5; /* BootLog.c:738 */
}

/* Host model of the fixed BootReset.c platform_halt_restart(): BootPower.h decides, then dispatch runs unchanged. */
static unsigned host_flush_predicate_hits;
static int host_platform_halt_restart(unsigned type, struct HostPanicLog *l)
{
  if (boot_power_panic_flush(type)) {
    ++host_flush_predicate_hits;
    host_boot_log_panic_flush(l);
  }
  return boot_power_dispatch(type, 1, 1, invoke);
}

static struct HostPanicLog ready_log(void)
{
  struct HostPanicLog l;
  memset(&l, 0, sizeof l);
  l.live = 1;
  l.panic_buffer = 1;
  l.region_open = 1;
  return l;
}

static void test_panic_flush_predicate(void)
{
  const unsigned others[] = {
    (unsigned)kPEHaltCPU, (unsigned)kPERestartCPU, (unsigned)kPEHangCPU, (unsigned)kPEUPSDelayHaltCPU,
    (unsigned)kPEPanicRestartCPU, (unsigned)kPEPanicSync, (unsigned)kPEPagingOff, (unsigned)kPEPanicBegin,
    (unsigned)kPEPanicEnd, (unsigned)kPEPanicRestartCPUNoCallouts, (unsigned)kPEPanicDiagnosticsInProgress, 999u
  };
  assert(boot_power_panic_flush(kPEPanicDiagnosticsDone) == 1);
  for (unsigned i = 0; i < sizeof others / sizeof others[0]; ++i)
    assert(boot_power_panic_flush(others[i]) == 0);
  printf("PASS A1_predicate: only kPEPanicDiagnosticsDone selects the flush\n");
}

static void test_panic_sequences(void)
{
  /* XNU 12377.121.6 debug.c:1476 kPEPanicBegin -> :1645 kPEPanicDiagnosticsDone -> :1700 kPEPanicRestartCPU. */
  struct HostPanicLog l = ready_log();
  unsigned before = calls;
  host_flush_predicate_hits = 0;
  assert(host_platform_halt_restart(kPEPanicBegin, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicDiagnosticsDone, &l) == 0);
  assert(l.writes == 2 && l.syncs == 1 && l.state == 5 && l.rounds == 1);
  assert(l.last_rel == 0 && l.panicked == 1 && l.panic_checks == 1);
  assert(host_platform_halt_restart(kPEPanicRestartCPU, &l) == -7 && last == 0x84000009u);
  assert(host_flush_predicate_hits == 1 && calls == before + 1);

  /* Same panic with DEBUGGER_OPTION_SKIP_PANICEND_CALLOUTS: debug.c:1394 sends kPEPanicRestartCPUNoCallouts. */
  l = ready_log();
  before = calls;
  host_flush_predicate_hits = 0;
  assert(host_platform_halt_restart(kPEPanicBegin, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicDiagnosticsDone, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicRestartCPUNoCallouts, &l) == -7 && last == 0x84000009u);
  assert(host_flush_predicate_hits == 1 && l.writes == 2 && l.syncs == 1 && calls == before + 1);

  /* Duplicate kPEPanicDiagnosticsDone (debug.c can send it in several branches): only one flush attempt. */
  l = ready_log();
  host_flush_predicate_hits = 0;
  assert(host_platform_halt_restart(kPEPanicBegin, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicDiagnosticsDone, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicDiagnosticsDone, &l) == 0);
  assert(host_flush_predicate_hits == 2);
  assert(l.writes == 2 && l.syncs == 1 && l.rounds == 1);
  assert(host_platform_halt_restart(kPEPanicRestartCPUNoCallouts, &l) == -7);
  printf("PASS A1_panic_sequences: Begin->DiagnosticsDone->RestartCPU/NoCallouts flushes once\n");
}

static void test_normal_shutdown_untouched(void)
{
  struct HostPanicLog l = ready_log();
  unsigned before = calls;
  host_flush_predicate_hits = 0;
  assert(host_platform_halt_restart(kPEHaltCPU, &l) == -7 && last == 0x84000008u);
  assert(host_flush_predicate_hits == 0 && l.panicked == 0 && l.writes == 0 && l.syncs == 0 && l.panic_checks == 0);
  assert(host_platform_halt_restart(kPEUPSDelayHaltCPU, &l) == -7 && last == 0x84000008u);
  assert(host_platform_halt_restart(kPERestartCPU, &l) == -7 && last == 0x84000009u);
  assert(host_platform_halt_restart(kPEPanicSync, &l) == 0);
  assert(host_platform_halt_restart(kPEPagingOff, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicEnd, &l) == 0);
  assert(host_platform_halt_restart(kPEPanicDiagnosticsInProgress, &l) == 0);
  assert(host_flush_predicate_hits == 0 && l.writes == 0 && calls == before + 3);
  printf("PASS A1_normal_shutdown: halt/restart/notifications never flush and keep PSCI mapping\n");
}

static void test_flush_guards(void)
{
  /* log=0 (resident E-014): no live header and no panic buffer; never calls native_ufs_log_panic(). */
  struct HostPanicLog l;
  memset(&l, 0, sizeof l);
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.panic_checks == 0 && l.writes == 0 && l.syncs == 0 && l.state == 0);

  /* log=1, writer not ready yet (boot_log_live == NULL): abandon without touching UFS. */
  l = ready_log();
  l.live = 0;
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.panic_checks == 0 && l.writes == 0 && l.syncs == 0);

  /* log=1, panic buffer allocation failed: abandon without touching UFS. */
  l = ready_log();
  l.panic_buffer = 0;
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.panic_checks == 0 && l.writes == 0 && l.syncs == 0);

  /* UFS log region unavailable (native_ufs_log_panic() == 0): abandon before any write. */
  l = ready_log();
  l.region_open = 0;
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.panic_checks == 1 && l.writes == 0 && l.syncs == 0 && l.rounds == 0);

  /* Success: message buffer write, then header write, then sync; state=5. */
  l = ready_log();
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.panic_checks == 1 && l.writes == 2 && l.last_rel == 0 && l.syncs == 1);
  assert(l.rounds == 1 && l.state == 5);

  /* A second notification after a successful flush does nothing. */
  host_boot_log_panic_flush(&l);
  assert(l.panic_checks == 1 && l.writes == 2 && l.syncs == 1 && l.rounds == 1);

  /* UFS write/sync failure: return values ignored (best effort), reset path is not blocked. */
  l = ready_log();
  l.write_fail = 1;
  host_boot_log_panic_flush(&l);
  assert(l.panicked == 1 && l.writes == 2 && l.syncs == 1 && l.state == 5);
  printf("PASS A1_flush_guards: log=0/not-ready/no-buffer/UFS-unavailable abandon; duplicate and failures bounded\n");
}

int main(void)
{
  const unsigned off[] = {kPEHaltCPU, kPEUPSDelayHaltCPU};
  const unsigned reset[] = {kPERestartCPU, kPEPanicRestartCPU, kPEPanicRestartCPUNoCallouts};
  for (unsigned i = 0; i < sizeof off / sizeof off[0]; ++i) {
    unsigned before = calls;
    assert(boot_power_dispatch(off[i], 0, 1, invoke) == -1 && calls == before);
    assert(boot_power_dispatch(off[i], 1, 0, invoke) == -7 && calls == before + 1);
    assert(last == 0x84000008u);
  }
  for (unsigned i = 0; i < sizeof reset / sizeof reset[0]; ++i) {
    unsigned before = calls;
    assert(boot_power_dispatch(reset[i], 1, 0, invoke) == -1 && calls == before);
    assert(boot_power_dispatch(reset[i], 0, 1, invoke) == -7 && calls == before + 1);
    assert(last == 0x84000009u);
  }
  const unsigned notifications[] = {kPEPanicSync, kPEPagingOff, kPEPanicBegin, kPEPanicEnd,
                                    kPEPanicDiagnosticsDone, kPEPanicDiagnosticsInProgress};
  unsigned before = calls;
  for (unsigned i = 0; i < sizeof notifications / sizeof notifications[0]; ++i)
    assert(boot_power_dispatch(notifications[i], 1, 1, invoke) == 0);
  assert(boot_power_dispatch(kPEHangCPU, 1, 1, invoke) == -1);
  assert(boot_power_dispatch(999, 1, 1, invoke) == -1 && calls == before);
  puts("PASS: platform power dispatch, unsupported calls and notification isolation");
  test_panic_flush_predicate();
  test_panic_sequences();
  test_normal_shutdown_untouched();
  test_flush_guards();
  puts("PASS: A1 panic flush policy and guards");
  return 0;
}
