// SPDX-License-Identifier: GPL-3.0-or-later

// fdatasync answers as fsync does: 0 for a file, EINVAL for a pipe or a socket, EBADF for a
// descriptor that is not open. msync and msync_nocancel check the address, the length, the
// flags and that the whole range is mapped, as XNU does.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

// libsystem_kernel has it; <unistd.h> does not declare it.
int fdatasync(int fd);

// msync_nocancel (405, B_msync_nocancel in kernel/gen/trap_names.inc) has no public wrapper;
// syscall(2) is deprecated on Darwin.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static int msync_nocancel(void* addr, size_t len, int flags) { return syscall(405, addr, len, flags); }
#pragma clang diagnostic pop

static void check_msync(int (*sync)(void*, size_t, int), int fd) {
  size_t page = (size_t)getpagesize();
  char* map = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  assert(map != MAP_FAILED);
  map[0] = 'y';
  assert(sync(map, 2 * page, MS_SYNC) == 0);
  assert(sync(map, 1, MS_ASYNC) == 0);
  assert(sync(map, page, 0) == 0);
  assert(sync(map, page, MS_INVALIDATE) == 0);
  errno = 0;
  assert(sync(map, page, MS_SYNC | MS_ASYNC) == -1 && errno == EINVAL);
  errno = 0;
  assert(sync(map, 0, MS_SYNC) == -1 && errno == EINVAL);
  errno = 0;
  assert(sync(map + 1, page, MS_SYNC) == -1 && errno == EINVAL);
  assert(munmap(map + page, page) == 0);
  errno = 0;
  assert(sync(map, 2 * page, MS_SYNC) == -1 && errno == ENOMEM);
  errno = 0;
  assert(sync(map + page, page, MS_ASYNC) == -1 && errno == ENOMEM);
  assert(munmap(map, page) == 0);
}

int main(void) {
  char path[] = "/tmp/syncfile.XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0 && unlink(path) == 0 && write(fd, "x", 1) == 1);
  assert(fdatasync(fd) == 0);
  assert(ftruncate(fd, 2 * getpagesize()) == 0);
  check_msync(msync, fd);
  check_msync(msync_nocancel, fd);
  int fds[2], sock = socket(AF_UNIX, SOCK_STREAM, 0);
  assert(pipe(fds) == 0 && sock >= 0);
  errno = 0;
  assert(fdatasync(fds[1]) == -1 && errno == EINVAL);
  errno = 0;
  assert(fdatasync(sock) == -1 && errno == EINVAL);
  assert(close(fd) == 0);
  errno = 0;
  assert(fdatasync(fd) == -1 && errno == EBADF);

  assert(close(fds[0]) == 0 && close(fds[1]) == 0 && close(sock) == 0);
  puts("done");
}
