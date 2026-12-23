// SPDX-License-Identifier: GPL-3.0-or-later

// wait4, posix_spawn, and execve given unmapped or read-only guest pointers return EFAULT,
// as XNU's copyin/copyout does, without crashing or reaping/spawning prematurely.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

// Origin of the Darwin interface constants below:
// - BSD_posix_spawn (244) matches B_posix_spawn in kernel/gen/trap_names.inc, generated from
//   XNU's syscall table by tools/gen_trap_names.py.
// - The (size, pointer) pair order in `ad` follows XNU's struct _posix_spawn_args_desc
//   (bsd/sys/spawn_internal.h: attr, file_actions, port_actions) as read by kernel/proc.cpp.
#define BSD_posix_spawn 244
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static int sys_posix_spawn(pid_t* pid, const char* path, const void* adesc, char* const argv[],
                           char* const envp[]) {
  return (int)syscall(BSD_posix_spawn, pid, path, adesc, argv, envp);
}
#pragma clang diagnostic pop

static pid_t spawn_exit(int code, int delay_ms) {
  pid_t pid = fork();
  assert(pid >= 0);
  if (pid == 0) {
    if (delay_ms > 0) usleep((useconds_t)delay_ms * 1000u);
    _exit(code);
  }
  return pid;
}

static void wait_until_zombie(pid_t pid) {
  siginfo_t info;
  memset(&info, 0, sizeof info);
  int r = waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT);
  assert(r == 0 && info.si_pid == pid);
}

static int exec_in_child(const char* path, char* const argv[], char* const envp[]) {
  pid_t pid = fork();
  assert(pid >= 0);
  if (pid == 0) {
    errno = 0;
    execve(path, argv, envp);
    _exit(errno ? errno : 255);
  }
  int st = 0;
  assert(waitpid(pid, &st, 0) == pid && WIFEXITED(st));
  return WEXITSTATUS(st);
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "child") == 0) return 0;

  size_t page = (size_t)getpagesize();
  void* bad = mmap(NULL, page, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  void* ro = mmap(NULL, page, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(bad != MAP_FAILED && ro != MAP_FAILED);

  // wait4: no child + PROT_NONE -> ECHILD
  errno = 0;
  assert(wait4(-1, bad, WNOHANG, NULL) == -1 && errno == ECHILD);

  // wait4: running child + WNOHANG + PROT_NONE -> 0
  pid_t running = spawn_exit(0, 150);
  errno = 0;
  assert(wait4(running, bad, WNOHANG, NULL) == 0);
  int st = 0;
  assert(wait4(running, &st, 0, NULL) == running && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  // wait4: exited child + PROT_NONE status* -> EFAULT, child stays waitable
  pid_t p1 = spawn_exit(42, 0);
  wait_until_zombie(p1);
  errno = 0;
  assert(wait4(p1, bad, 0, NULL) == -1 && errno == EFAULT);
  st = 0;
  assert(wait4(p1, &st, 0, NULL) == p1 && WIFEXITED(st) && WEXITSTATUS(st) == 42);

  // wait4: exited child + PROT_READ status* -> EFAULT, child stays waitable
  pid_t p2 = spawn_exit(43, 0);
  wait_until_zombie(p2);
  errno = 0;
  assert(wait4(p2, ro, 0, NULL) == -1 && errno == EFAULT);
  st = 0;
  assert(wait4(p2, &st, 0, NULL) == p2 && WIFEXITED(st) && WEXITSTATUS(st) == 43);

  // wait4: exited child + valid status* + PROT_READ rusage* -> EFAULT, child stays waitable
  pid_t p3 = spawn_exit(44, 0);
  wait_until_zombie(p3);
  st = 0;
  errno = 0;
  assert(wait4(p3, &st, 0, ro) == -1 && errno == EFAULT);
  st = 0;
  assert(wait4(p3, &st, 0, NULL) == p3 && WIFEXITED(st) && WEXITSTATUS(st) == 44);

  // wait4: exited child + valid status* + PROT_NONE rusage* -> EFAULT, child stays waitable
  pid_t p4 = spawn_exit(45, 0);
  wait_until_zombie(p4);
  st = 0;
  errno = 0;
  assert(wait4(p4, &st, 0, bad) == -1 && errno == EFAULT);
  st = 0;
  assert(wait4(p4, &st, 0, NULL) == p4 && WIFEXITED(st) && WEXITSTATUS(st) == 45);

  // wait4: exited child + valid status* + PROT_WRITE-only rusage* succeeds.
  void* wo = mmap(NULL, page, PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (wo != MAP_FAILED) {
    pid_t p5 = spawn_exit(46, 0);
    wait_until_zombie(p5);
    st = 0;
    errno = 0;
    assert(wait4(p5, &st, 0, wo) == p5 && WIFEXITED(st) && WEXITSTATUS(st) == 46);
    munmap(wo, page);
  }

  // SYS_posix_spawn fault tests
  char* good_argv[] = {argv[0], "child", NULL};
  char* good_envp[] = {NULL};
  char* bad_argv0[] = {bad, NULL};
  pid_t out_pid = -1;

  errno = 0;
  assert(sys_posix_spawn(&out_pid, bad, NULL, good_argv, good_envp) == -1 && errno == EFAULT);
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], NULL, bad, good_envp) == -1 && errno == EFAULT);
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], NULL, bad_argv0, good_envp) == -1 && errno == EFAULT);
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], NULL, good_argv, bad) == -1 && errno == EFAULT);
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], bad, good_argv, good_envp) == -1 && errno == EFAULT);

  // Use a zeroed 512-byte buffer so trailing fields past any struct version remain 0.
  uint64_t ad[64];
  memset(ad, 0, sizeof ad);
  ad[0] = 16;  // attr_size
  ad[1] = (uint64_t)bad;
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], ad, good_argv, good_envp) == -1 && errno == EFAULT);

  memset(ad, 0, sizeof ad);
  ad[2] = 1048;  // file_actions_size (header + one action)
  ad[3] = (uint64_t)bad;
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], ad, good_argv, good_envp) == -1 && errno == EFAULT);

  memset(ad, 0, sizeof ad);
  ad[4] = 32;  // port_actions_size
  ad[5] = (uint64_t)bad;
  errno = 0;
  assert(sys_posix_spawn(&out_pid, argv[0], ad, good_argv, good_envp) == -1 && errno == EFAULT);

  // Unmapped or read-only pid*: XNU spawns the child and ignores the failed pid copyout
  // without crashing the kernel.
  assert(sys_posix_spawn(bad, argv[0], NULL, good_argv, good_envp) == 0);
  st = 0;
  assert(waitpid(-1, &st, 0) > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
  assert(sys_posix_spawn(ro, argv[0], NULL, good_argv, good_envp) == 0);
  st = 0;
  assert(waitpid(-1, &st, 0) > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  // execve fault tests
  assert(exec_in_child(bad, good_argv, good_envp) == EFAULT);
  assert(exec_in_child(argv[0], bad, good_envp) == EFAULT);
  assert(exec_in_child(argv[0], bad_argv0, good_envp) == EFAULT);
  assert(exec_in_child(argv[0], good_argv, bad) == EFAULT);

  // Valid posix_spawn still works (including multi-page arguments).
  static char big_arg[12288];
  memset(big_arg, 'a', sizeof big_arg - 1);
  big_arg[sizeof big_arg - 1] = '\0';
  char* big_argv[] = {argv[0], "child", big_arg, NULL};
  out_pid = -1;
  assert(sys_posix_spawn(&out_pid, argv[0], NULL, big_argv, good_envp) == 0 && out_pid > 0);
  st = 0;
  assert(waitpid(out_pid, &st, 0) == out_pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  printf("done\n");
  return 0;
}
