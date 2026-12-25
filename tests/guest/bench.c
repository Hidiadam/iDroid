// SPDX-License-Identifier: GPL-3.0-or-later

// Times the kernel's basic operations, to compare places ikernel runs (as adb's shell
// user, inside the Android app) and builds of it (scripts/bench-compare.py): milliseconds
// for a fixed count of each.
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static double now_ms(void) {
  static mach_timebase_info_data_t tb;
  if (!tb.denom) mach_timebase_info(&tb);
  return (double)mach_absolute_time() * tb.numer / tb.denom / 1e6;
}
static void* nothing(void* a) { return a; }
// A workload that fails returns sooner than one that works: no timing is printed for it, and
// no "done" (scripts/bench-compare.py takes neither for a result).
static void must(int ok, const char* what, int i) {
  if (ok) return;
  printf("FAILED %s (round %d)\n", what, i);
  exit(1);
}

int main(int argc, char** argv) {
  if (argc > 1) {  // bench N: only N kernel entries (to profile the trap path)
    long n = atol(argv[1]);
    double t0 = now_ms();
    for (long i = 0; i < n; ++i) getppid();
    printf("getppid x%ld: %.0f ms, %.2f us each\ndone\n", n, now_ms() - t0, (now_ms() - t0) * 1000 / n);
    return 0;
  }
  double t = now_ms();
  for (int i = 0; i < 200000; ++i) getppid();
  printf("%-26s %10.2f ms\n", "getppid x200000", now_ms() - t);

  t = now_ms();
  for (int i = 0; i < 50000; ++i) {
    mach_port_t p = MACH_PORT_NULL;
    must(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) == KERN_SUCCESS, "mach_port_allocate", i);
    // Not mach_port_destroy: ikernel does not answer that call (MIG 3205) yet, so it timed
    // an error and left every port behind.
    must(mach_port_destruct(mach_task_self(), p, 0, 0) == KERN_SUCCESS, "mach_port_destruct", i);
  }
  printf("%-26s %10.2f ms\n", "port alloc+destruct x50000", now_ms() - t);

  t = now_ms();
  for (int i = 0; i < 20000; ++i) {
    struct stat st;
    must(stat("/usr/lib/dyld", &st) == 0, "stat", i);
    int fd = open("/usr/lib/dyld", O_RDONLY);
    must(fd >= 0, "open", i);
    must(close(fd) == 0, "close", i);
  }
  printf("%-26s %10.2f ms\n", "stat+open+close x20000", now_ms() - t);

  t = now_ms();
  for (int i = 0; i < 20000; ++i) {
    void* m = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    must(m != MAP_FAILED, "mmap", i);
    *(char*)m = 1;
    must(munmap(m, 1 << 16) == 0, "munmap", i);
  }
  printf("%-26s %10.2f ms\n", "mmap+touch+munmap x20000", now_ms() - t);

  t = now_ms();
  for (int i = 0; i < 3000; ++i) {
    pthread_t th;
    must(pthread_create(&th, NULL, nothing, NULL) == 0, "pthread_create", i);
    must(pthread_join(th, NULL) == 0, "pthread_join", i);
  }
  printf("%-26s %10.2f ms\n", "thread create+join x3000", now_ms() - t);

  t = now_ms();
  for (int i = 0; i < 200; ++i) {
    pid_t pid = fork();
    if (pid == 0) _exit(0);
    must(pid > 0, "fork", i);
    int st = -1;
    must(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0, "waitpid", i);
  }
  printf("%-26s %10.2f ms\n", "fork+exit+wait x200", now_ms() - t);

  {
    int kq = kqueue();
    must(kq >= 0, "kqueue user", 0);
    struct kevent ch, ev;
    EV_SET(&ch, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    must(kevent(kq, &ch, 1, NULL, 0, NULL) == 0, "kevent user add", 0);
    EV_SET(&ch, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    t = now_ms();
    for (int i = 0; i < 50000; ++i) {
      must(kevent(kq, &ch, 1, &ev, 1, NULL) == 1, "kevent user", i);
    }
    printf("%-26s %10.2f ms\n", "kevent user x50000", now_ms() - t);
    must(close(kq) == 0, "close kq user", 0);
  }

  {
    int kq = kqueue();
    int p[2];
    must(kq >= 0 && pipe(p) == 0, "kqueue pipe setup", 0);
    struct kevent ch, ev;
    EV_SET(&ch, p[0], EVFILT_READ, EV_ADD | EV_DISPATCH, 0, 0, NULL);
    must(kevent(kq, &ch, 1, NULL, 0, NULL) == 0, "kevent pipe add", 0);
    EV_SET(&ch, p[0], EVFILT_READ, EV_ENABLE, 0, 0, NULL);
    char b = 'x';
    t = now_ms();
    for (int i = 0; i < 20000; ++i) {
      must(write(p[1], &b, 1) == 1, "kevent pipe write", i);
      must(kevent(kq, i == 0 ? NULL : &ch, i == 0 ? 0 : 1, &ev, 1, NULL) == 1, "kevent pipe", i);
      must(read(p[0], &b, 1) == 1, "kevent pipe read", i);
    }
    printf("%-26s %10.2f ms\n", "kevent pipe x20000", now_ms() - t);
    must(close(p[0]) == 0 && close(p[1]) == 0 && close(kq) == 0, "close kq pipe", 0);
  }

  printf("done\n");
  return 0;
}
