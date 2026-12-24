/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* macOS 27.3 on liuqin: the core's macos-droidvm-k27-parity.patch makes exit() call the board's
   native_exit_trace behind a weak_import ("the user frames of WindowServer and loginwindow", BootUiTraceProbe.c
   of the sheng device). This board does not carry that probe; an arm64e kernel link cannot leave a weak import
   undefined, so the board supplies the absence. The kernel's own "if (native_exit_trace)" then skips it. */
__attribute__((weak, visibility("hidden"))) void native_exit_trace(int pid, const char *name, int status) {
  (void)pid; (void)name; (void)status;
}
