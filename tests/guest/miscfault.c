// SPDX-License-Identifier: GPL-3.0-or-later

// A small BSD call given a pointer that is not mapped answers EFAULT, as XNU's copyin/copyout
// does, and the process goes on: getrusage, gethostuuid, memorystatus_get_level, iopolicysys
// and csrctl. A good pointer still gets its answer.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

// The BSD numbers are called directly: syscall(2) is deprecated on Darwin, and gethostuuid
// (142), memorystatus_get_level (453) and csrctl (483) are not all in the iOS SDK's headers,
// so no libc wrapper stands between the pointer and the kernel's EFAULT.
// Origin of these numbers: the BSD system call numbers in kernel/gen/trap_names.inc
// (B_gethostuuid, B_iopolicysys, B_memorystatus_get_level, B_csrctl), which
// tools/gen_trap_names.py generates from XNU's system call table. The four values below
// (142, 322, 453, 483) agree with that table.
#define BSD_gethostuuid 142
#define BSD_thread_selfcounts 186
#define BSD_iopolicysys 322
#define BSD_auditon 351
#define BSD_getaudit_addr 357
#define BSD_memorystatus_get_level 453
#define BSD_csrctl 483
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static long bsd(int number, long a, long b, long c) { return syscall(number, a, b, c); }
#pragma clang diagnostic pop

int main(void) {
  size_t page = (size_t)getpagesize();
  void* bad = mmap(NULL, page, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  void* ro = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(bad != MAP_FAILED && ro != MAP_FAILED);
  struct timespec timeout = {0, 0};

  struct rusage ru;
  assert(getrusage(RUSAGE_SELF, &ru) == 0);
  errno = 0;
  assert(getrusage(RUSAGE_SELF, bad) == -1 && errno == EFAULT);

  uint8_t uuid[16] = {0};
  assert(bsd(BSD_gethostuuid, (long)uuid, (long)&timeout, 0) == 0);
  errno = 0;
  assert(bsd(BSD_gethostuuid, (long)bad, (long)&timeout, 0) == -1 && errno == EFAULT);

  int level = -1;
  assert(bsd(BSD_memorystatus_get_level, (long)&level, 0, 0) == 0 && level >= 0);
  errno = 0;
  assert(bsd(BSD_memorystatus_get_level, (long)bad, 0, 0) == -1 && errno == EFAULT);

  int param[3] = {0, 0, 0};  // IOPOL_CMD_GET, scope process, type default
  assert(bsd(BSD_iopolicysys, 1, (long)param, 0) == 0);
  errno = 0;
  assert(bsd(BSD_iopolicysys, 1, (long)bad, 0) == -1 && errno == EFAULT);

  uint32_t config = 1;
  assert(bsd(BSD_csrctl, 1, (long)&config, sizeof config) == 0 && config == 0);
  errno = 0;
  assert(bsd(BSD_csrctl, 1, (long)bad, sizeof config) == -1 && errno == EFAULT);

  uint8_t ainfo[48] = {0};
  assert(bsd(BSD_getaudit_addr, (long)ainfo, sizeof ainfo, 0) == 0);
  /* Seed valid auditinfo_addr_t (including asid at +36) before making ro read-only. */
  __builtin_memcpy(ro, ainfo, sizeof ainfo);
  assert(mprotect(ro, page, PROT_READ) == 0);

  errno = 0;
  assert(bsd(BSD_getaudit_addr, (long)bad, sizeof ainfo, 0) == -1 && errno == EFAULT);
  errno = 0;
  assert(bsd(BSD_getaudit_addr, (long)ro, sizeof ainfo, 0) == -1 && errno == EFAULT);
  errno = 0;
  assert(bsd(BSD_getaudit_addr, 0, sizeof ainfo, 0) == -1 && errno == EFAULT);

  assert(bsd(BSD_auditon, 32 /*A_GETSINFO_ADDR*/, (long)ainfo, sizeof ainfo) == 0);
  errno = 0;
  assert(bsd(BSD_auditon, 32, (long)bad, sizeof ainfo) == -1 && errno == EFAULT);
  errno = 0;
  assert(bsd(BSD_auditon, 32, (long)ro, sizeof ainfo) == -1 && errno == EFAULT);

  // Keep byte-prefix copy semantics on 44-byte buffer (verified on arm64 macOS XNU:
  // getaudit_addr(rw, 44) returns 0 and writes the low 4 bytes of flags at offset 40).
  uint8_t ainfo44[44] = {0};
  assert(bsd(BSD_getaudit_addr, (long)ainfo44, sizeof ainfo44, 0) == 0);

  uint8_t counts[16] = {0};
  assert(bsd(BSD_thread_selfcounts, 1, (long)counts, sizeof counts) == 0);
  void* big_rw = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(big_rw != MAP_FAILED);
  assert(bsd(BSD_thread_selfcounts, 1, (long)big_rw, 16384) == 0);
  assert(munmap(big_rw, 16384) == 0);
  errno = 0;
  assert(bsd(BSD_thread_selfcounts, 1, (long)bad, sizeof counts) == -1 && errno == EFAULT);
  errno = 0;
  assert(bsd(BSD_thread_selfcounts, 1, (long)ro, sizeof counts) == -1 && errno == EFAULT);

  // os_fault_with_payload (B_os_fault_with_payload = 529 in kernel/gen/trap_names.inc):
  // real arm64 macOS XNU returns 0 without failing when the reason string is unreadable.
  #pragma clang diagnostic push
  #pragma clang diagnostic ignored "-Wdeprecated-declarations"
  assert(syscall(529, 0, 0, 0, 0, bad, 0) == 0);
  #pragma clang diagnostic pop

  assert(munmap(bad, page) == 0);
  assert(munmap(ro, page) == 0);
  puts("done");
}
