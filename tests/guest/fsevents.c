// SPDX-License-Identifier: GPL-3.0-or-later
// /dev/fsevents as fseventsd uses it: what each call that changes a directory's entries says of
// itself, to whom, and what a watcher is told when it was too slow. The changes are made by a
// child, as every other process's are. ikernel makes events for a macOS guest alone: on iOS this
// tests who may watch, what is refused, the descriptors, and that a watcher hears nothing.
// The macOS part is written to XNU's behavior, to be run on a Mac too (as root).
// "bench DIR" instead times the calls that make events, in a new directory of its own in DIR,
// and "bench DIR watched" with a watcher that keeps up.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/event.h>
#include <sys/fileport.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// <sys/fsevents.h>, which the iOS SDK has not.
enum { CREATE_FILE = 0, DELETE = 1, RENAME = 3, CREATE_DIR = 7, TYPES = 15, DROPPED = 999 };
enum { ARG_STRING = 2, ARG_INT64 = 5, ARG_INO = 7, ARG_UID = 8, ARG_DEV = 9, ARG_MODE = 10, ARG_GID = 11, ARG_FINFO = 12, ARG_DONE = 0xb33f };
#define MODE_HLINK (1u << 31)
struct clone_args { int8_t *list; int32_t count, depth; int32_t *fd; };
#pragma pack(push, 4)
struct filter_args { uint32_t count; dev_t *devices; };
#pragma pack(pop)
#define CLONE _IOW('s', 1, struct clone_args)
#define DEVICE_FILTER _IOW('s', 100, struct filter_args)
#define WANT_COMPACT _IO('s', 101)
#define GET_CURRENT_ID _IOR('s', 103, uint64_t)

static int failures;
#define CHECK(ok, ...) do { if (!(ok)) { ++failures; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf(" (errno %d)\n", errno); } } while (0)
#define MUST(ok) do { if (!(ok)) { printf("FAIL line %d: %s: %s\n", __LINE__, #ok, strerror(errno)); exit(1); } } while (0)

struct file { char path[1100]; uint64_t ino; int32_t dev; uint32_t mode, uid, doc; int info; };
struct event { int32_t type, pid; struct file f[2]; int files; uint64_t time; int raw_args; };

static int device;
static char dir[PATH_MAX], real[PATH_MAX];  // dir, and as an event names it

static int make_watcher(const int8_t *list, int count, int depth) {
  int fd = -1;
  struct clone_args args = {(int8_t *)list, count, depth, &fd};
  return ioctl(device, CLONE, &args) ? -1 : fd;
}
static int watch_all(int depth) {
  int8_t list[TYPES];
  memset(list, 1, sizeof list);
  return make_watcher(list, TYPES, depth);
}

// Takes one record at p: its size, or 0 where it is malformed.
static size_t parse(const uint8_t *p, size_t n, struct event *e) {
  memset(e, 0, sizeof *e);
  if (n < 10) return 0;
  memcpy(&e->type, p, 4);
  memcpy(&e->pid, p + 4, 4);
  size_t at = 8;
  while (at + 2 <= n) {
    uint16_t type, len;
    memcpy(&type, p + at, 2);
    at += 2;
    if (type == ARG_DONE) return at;
    if (at + 2 > n) return 0;
    memcpy(&len, p + at, 2);
    at += 2;
    if (at + len > n) return 0;
    const uint8_t *v = p + at;
    at += len;
    ++e->raw_args;
    if (type == ARG_STRING) {
      if (e->files == 2 || len > sizeof e->f[0].path || !len || v[len - 1]) return 0;
      memcpy(e->f[e->files++].path, v, len);
      continue;
    }
    struct file *f = &e->f[e->files ? e->files - 1 : 0];
    if (type == ARG_FINFO && len == 24) {
      memcpy(&f->ino, v, 8); memcpy(&f->dev, v + 8, 4); memcpy(&f->mode, v + 12, 4);
      memcpy(&f->uid, v + 16, 4); memcpy(&f->doc, v + 20, 4);
      f->info = 1;
    } else if (type == ARG_INO && len == 8) { memcpy(&f->ino, v, 8); ++f->info; }
    else if (type == ARG_DEV && len == 4) { memcpy(&f->dev, v, 4); ++f->info; }
    else if (type == ARG_MODE && len == 4) { memcpy(&f->mode, v, 4); ++f->info; }
    else if (type == ARG_UID && len == 4) { memcpy(&f->uid, v, 4); ++f->info; }
    else if (type == ARG_GID && len == 4) { memcpy(&f->doc, v, 4); ++f->info; }
    else if (type == ARG_INT64 && len == 8) memcpy(&e->time, v, 8);
    else return 0;
  }
  return 0;
}

static int readable(int fd, int ms) {
  struct pollfd p = {fd, POLLIN, 0};
  return poll(&p, 1, ms) == 1 && (p.revents & POLLIN);
}

// The events about files under dir that fd has, waiting until it has had none for a while.
// Others' (a whole system may run) are left out, as are those of types ikernel does not make.
static struct event events[4096];
static int nevents, ndropped;
static void collect(int fd) {
  static uint8_t buf[65536];
  nevents = ndropped = 0;
  while (readable(fd, 300)) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0) { CHECK(0, "read %zd", n); return; }
    for (size_t at = 0; at < (size_t)n;) {
      struct event e;
      size_t size = parse(buf + at, n - at, &e);
      if (!size) { CHECK(0, "a malformed record at %zu of %zd", at, n); return; }
      at += size;
      if (e.type == DROPPED) { ++ndropped; CHECK(e.pid == 0 && !e.raw_args, "a dropped record is only that"); continue; }
      int kept = e.type == CREATE_FILE || e.type == DELETE || e.type == RENAME || e.type == CREATE_DIR;
      if (kept && !strncmp(e.f[0].path, real, strlen(real)) && nevents < 4096) events[nevents++] = e;
    }
  }
}

static const char *in(const char *name) {
  static char path[4][PATH_MAX];
  static int i;
  char *p = path[i++ % 4];
  snprintf(p, PATH_MAX, "%s/%s", dir, name);
  return p;
}
static int is(const struct file *f, const char *name) {
  size_t n = strlen(real);
  return !strncmp(f->path, real, n) && f->path[n] == '/' && !strcmp(f->path + n + 1, name);
}
static void make(const char *name) {
  int fd = open(in(name), O_CREAT | O_EXCL | O_WRONLY, 0640);
  MUST(fd >= 0);
  close(fd);
}
// Runs fn in a child, whose pid is the events'.
static pid_t by_child(void (*fn)(void)) {
  fflush(stdout);
  pid_t pid = fork();
  MUST(pid >= 0);
  if (!pid) { failures = 0; fn(); fflush(stdout); _exit(failures != 0); }
  int status;
  MUST(waitpid(pid, &status, 0) == pid);
  CHECK(status == 0, "the child failed: %#x", status);
  return pid;
}

static int links;  // Android has an app make none
static void changes(void) {
  make("a");
  MUST(!mkdir(in("d"), 0750));
  MUST(!symlink("nowhere", in("s")));
  MUST(!mkfifo(in("p"), 0600));
  MUST(!rename(in("a"), in("b")));
  make("c");
  MUST(!rename(in("b"), in("c")));                         // replaces
  make("e");
  MUST(!renamex_np(in("c"), in("e"), RENAME_SWAP));
  MUST(!rename(in("d"), in("d2")));
  MUST(!rmdir(in("d2")));
  MUST(!unlinkat(AT_FDCWD, in("s"), 0));
  close(open(in("c"), O_CREAT | O_WRONLY, 0600));          // makes nothing
  CHECK(mkdir(in("c"), 0700) && unlink(in("none")), "calls that fail");
  MUST(!clonefile(in("c"), in("k"), 0));
  MUST(!unlink(in("k")) && !unlink(in("c")) && !unlink(in("e")));
  if (links) MUST(!link(in("p"), in("h")) && !unlink(in("h")));
  MUST(!unlink(in("p")));
}

struct expect { int type; const char *from, *to; int to_info; uint32_t mode, mask; };
static void check_changes(int fd, pid_t pid, int compact, int32_t dev) {
  static const struct expect all[] = {
    {CREATE_FILE, "a", 0, 0, S_IFREG | 0640, ~0u}, {CREATE_DIR, "d", 0, 0, S_IFDIR | 0750, ~0u},
    {CREATE_FILE, "s", 0, 0, S_IFLNK, S_IFMT},     {CREATE_FILE, "p", 0, 0, S_IFIFO | 0600, ~0u},
    {RENAME, "a", "b", 0, S_IFREG, S_IFMT},        {CREATE_FILE, "c", 0, 0, S_IFREG, S_IFMT},
    {RENAME, "b", "c", 1, S_IFREG, S_IFMT},        {CREATE_FILE, "e", 0, 0, S_IFREG, S_IFMT},
    {RENAME, "c", "e", 1, S_IFREG, S_IFMT},        {RENAME, "e", "c", 1, S_IFREG, S_IFMT},
    {RENAME, "d", "d2", 0, S_IFDIR, S_IFMT},       {DELETE, "d2", 0, 0, S_IFDIR, S_IFMT},
    {DELETE, "s", 0, 0, S_IFLNK, S_IFMT},          {CREATE_FILE, "k", 0, 0, S_IFREG, S_IFMT},
    {DELETE, "k", 0, 0, S_IFREG, S_IFMT},          {DELETE, "c", 0, 0, S_IFREG, S_IFMT},
    {DELETE, "e", 0, 0, S_IFREG, S_IFMT},
    {CREATE_FILE, "h", 0, 0, S_IFIFO | MODE_HLINK, S_IFMT | MODE_HLINK},
    {DELETE, "h", 0, 0, S_IFIFO | MODE_HLINK, S_IFMT | MODE_HLINK},
    {DELETE, "p", 0, 0, S_IFIFO, S_IFMT},
  };
  const int unlinked = sizeof all / sizeof *all - 3, count = unlinked + (links ? 3 : 1), info = compact ? 1 : 5;
  collect(fd);
  CHECK(nevents == count && !ndropped, "%d events for %d changes, %d dropped", nevents, count, ndropped);
  uint64_t last = 0;
  for (int i = 0; i < nevents && i < count; ++i) {
    const struct event *e = &events[i];
    const struct expect *x = &all[i >= unlinked && !links ? i + 2 : i];
    CHECK(e->type == x->type && is(&e->f[0], x->from) && e->files == (x->to ? 2 : 1) &&
              (!x->to || is(&e->f[1], x->to)), "event %d: type %d %s %s", i, e->type, e->f[0].path, e->f[1].path);
    CHECK((e->f[0].mode & x->mask) == x->mode, "event %d (%s): mode %#o", i, x->from, e->f[0].mode);
    CHECK(e->pid == pid && e->f[0].uid == geteuid() && e->f[0].dev == dev && e->f[0].ino && !e->f[0].doc,
          "event %d: pid %d uid %u dev %#x ino %llu doc %u", i, e->pid, e->f[0].uid, e->f[0].dev, e->f[0].ino, e->f[0].doc);
    CHECK(e->f[0].info == info && e->f[1].info == (x->to_info ? info : 0), "event %d: info %d, %d", i, e->f[0].info, e->f[1].info);
    CHECK(e->time >= last, "event %d: earlier than the one before", i);
    last = e->time;
  }
  if (nevents < count) return;
  CHECK(events[0].f[0].ino == events[4].f[0].ino && events[6].f[0].ino == events[0].f[0].ino &&
            events[6].f[1].ino == events[5].f[0].ino, "a rename has both files as they were");
  CHECK(events[8].f[0].ino == events[9].f[1].ino && events[8].f[1].ino == events[9].f[0].ino, "a swap is two renames");
}

static void two(void) { make("x"); MUST(!unlink(in("x"))); }
static void burst(void) {
  char name[32];
  for (int i = 0; i < 40; ++i) { snprintf(name, sizeof name, "n%d", i); make(name); }
  for (int i = 0; i < 40; ++i) { snprintf(name, sizeof name, "n%d", i); MUST(!unlink(in(name))); }
}

static void *churn(void *failed) {
  for (int i = 0; i < 200; ++i) {
    int fd = watch_all(16);
    if (fd < 0) { if (errno != ENOSPC) *(int *)failed = errno; continue; }
    int copy = dup(fd);
    close(fd);
    close(copy);
  }
  return NULL;
}

// The device's number in a spawned program, once an action closed or replaced it there, is not the
// device's any more, whatever is opened at it.
extern char **environ;
static const char *self;
static int spawned(posix_spawn_file_actions_t *actions, short flags, const char *mode, int fd) {
  char number[16];
  snprintf(number, sizeof number, "%d", fd);
  char *args[] = {(char *)self, (char *)mode, number, NULL};
  posix_spawnattr_t attr;
  pid_t pid;
  int status = -1;
  MUST(!posix_spawnattr_init(&attr) && !posix_spawnattr_setflags(&attr, flags));
  int e = posix_spawn(&pid, self, actions, &attr, args, environ);
  CHECK(!e, "spawn: %s", strerror(e));
  if (!e) MUST(waitpid(pid, &status, 0) == pid);
  posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(actions);
  return status;
}
static int spawned_device(int fd) {  // in that program: 0 where fd makes no watcher, 3 where it does
  for (int i = 0; i < 1024 && fcntl(fd, F_GETFD) < 0; ++i)
    if (open("/dev/null", O_RDONLY) < 0) return 4;
  int8_t list[TYPES] = {0};
  device = fd;
  return fcntl(fd, F_GETFD) < 0 ? 5 : make_watcher(list, TYPES, 0) < 0 ? 0 : 3;
}
static void check_spawned_device(void) {
  posix_spawn_file_actions_t a;
  int null = open("/dev/null", O_RDONLY), status;
  MUST(null >= 0);
  MUST(!posix_spawn_file_actions_init(&a) && !posix_spawn_file_actions_addclose(&a, device));
  CHECK(!(status = spawned(&a, 0, "device", device)), "the device closed by an action: %#x", status);
  MUST(!posix_spawn_file_actions_init(&a) && !posix_spawn_file_actions_addopen(&a, device, "/dev/null", O_RDONLY, 0));
  CHECK(!(status = spawned(&a, 0, "device", device)), "the device replaced by an open: %#x", status);
  MUST(!posix_spawn_file_actions_init(&a) && !posix_spawn_file_actions_adddup2(&a, null, device));
  CHECK(!(status = spawned(&a, 0, "device", device)), "the device replaced by a duplicate: %#x", status);
  MUST(!posix_spawn_file_actions_init(&a));
  CHECK(!(status = spawned(&a, POSIX_SPAWN_CLOEXEC_DEFAULT, "device", device)), "the device closed by default: %#x", status);
  MUST(!posix_spawn_file_actions_init(&a) && !posix_spawn_file_actions_adddup2(&a, device, 40));
  CHECK((status = spawned(&a, 0, "device", 40)) == 3 << 8, "a duplicate an action made is the device: %#x", status);
  close(null);
}

// A watcher sent to a process that had none, in a message or as a fileport.
static int idle;
static void receive_watcher(int by_port) {
  int pair[2], status, fd = -1;
  mach_port_t task = mach_task_self(), port, old = MACH_PORT_NULL;
  struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_port_descriptor_t p; mach_msg_trailer_t t; } m;
  union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } control;
  char byte = 0;
  struct iovec part = {&byte, 1};
  struct msghdr msg = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control};
  alarm(30);
  MUST(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  MUST(!mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &port));
  MUST(!mach_port_insert_right(task, port, port, MACH_MSG_TYPE_MAKE_SEND));
  MUST(!task_get_special_port(task, TASK_BOOTSTRAP_PORT, &old) && !task_set_special_port(task, TASK_BOOTSTRAP_PORT, port));
  pid_t pid = fork();
  MUST(pid >= 0);
  if (!pid) {
    int sent = watch_all(0);
    MUST(sent >= 0);
    if (by_port) {
      fileport_t name;
      mach_port_t to;
      MUST(!fileport_makeport(sent, &name) && !task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &to));
      memset(&m, 0, sizeof m);
      m.h.msgh_bits = MACH_MSGH_BITS_COMPLEX | MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
      m.h.msgh_size = offsetof(__typeof__(m), t);
      m.h.msgh_remote_port = to;
      m.b.msgh_descriptor_count = 1;
      m.p.name = name;
      m.p.disposition = MACH_MSG_TYPE_COPY_SEND;
      m.p.type = MACH_MSG_PORT_DESCRIPTOR;
      MUST(!mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, 0, MACH_MSG_TIMEOUT_NONE, 0));
    } else {
      control.h = (struct cmsghdr){.cmsg_len = CMSG_LEN(sizeof sent), .cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS};
      memcpy(CMSG_DATA(&control.h), &sent, sizeof sent);
      MUST(sendmsg(pair[1], &msg, 0) == 1);
    }
    MUST(read(pair[1], &byte, 1) == 1);  // received
    make("t");
    MUST(!unlink(in("t")));
    _exit(0);
  }
  task_set_special_port(task, TASK_BOOTSTRAP_PORT, old);
  if (by_port) {
    MUST(!mach_msg(&m.h, MACH_RCV_MSG, 0, sizeof m, port, 10000, 0));
    fd = fileport_makefd(m.p.name);
  } else {
    MUST(recvmsg(pair[0], &msg, 0) == 1 && msg.msg_controllen >= CMSG_LEN(sizeof fd));
    memcpy(&fd, CMSG_DATA(&control.h), sizeof fd);
  }
  MUST(fd >= 0);
  char bytes[4096];
  MUST(!fcntl(fd, F_SETFL, O_NONBLOCK));  // for a kernel that knows no watcher here
  CHECK(read(fd, bytes, 2047) < 0 && errno == EINVAL, "a watcher that was sent, by %s, is one", by_port ? "port" : "message");
  MUST(!fcntl(fd, F_SETFL, 0));
  MUST(write(pair[0], "x", 1) == 1 && waitpid(pid, &status, 0) == pid && !status);
  if (!idle) {
    collect(fd);
    CHECK(nevents == 2, "%d events of 2 from a watcher that was sent", nevents);
  }
}
static void receive_message(void) { receive_watcher(0); }
static void receive_port(void) { receive_watcher(1); }

static void one(void) { make("y"); }
static void *read_one(void *fd) {
  static char bytes[4096];
  return (void *)(intptr_t)read(*(int *)fd, bytes, sizeof bytes);
}
static void check_reads(void) {
  // The number a read waits on is replaced, and a duplicate of it left.
  int fd = watch_all(0), copy = dup(fd), number = fd, null = open("/dev/null", O_RDONLY);
  MUST(fd >= 0 && copy >= 0 && null >= 0);
  pthread_t reader;
  void *got;
  MUST(!pthread_create(&reader, NULL, read_one, &number));
  usleep(300000);
  MUST(dup2(null, fd) == fd);
  by_child(one);
  MUST(!pthread_join(reader, &got));
  CHECK((intptr_t)got > 10, "a read whose number was replaced: %ld", (long)(intptr_t)got);
  CHECK(!readable(copy, 300), "a duplicate with nothing to read is readable");
  MUST(!unlink(in("y")));
  collect(copy);
  CHECK(nevents == 1, "%d events of 1 through the duplicate", nevents);
  close(null);
  close(fd);

  // Into several parts, of which none has the room a read needs.
  static uint8_t bytes[2048];
  struct iovec parts[] = {{bytes, 0}, {bytes, 1000}, {bytes + 1000, 0}, {bytes + 1000, 1048}};
  by_child(burst);
  CHECK(readv(copy, parts, 3) < 0 && errno == EINVAL, "parts with too little room");
  CHECK(readv(copy, parts, 0) < 0 && errno == EINVAL, "no parts");
  ssize_t n = readv(copy, parts, 4);
  CHECK(n > 1000 && n <= 2048, "a read into parts: %zd", n);
  int whole = 0;
  for (size_t at = 0; n > 0 && at < (size_t)n; ++whole) {
    struct event e;
    size_t size = parse(bytes + at, n - at, &e);
    if (!size) { CHECK(0, "a malformed record at %zu of %zd", at, n); break; }
    at += size;
  }
  CHECK(whole > 4, "%d records in parts", whole);
  close(copy);
}

static void spawned_file(void) {
  for (int i = 0; i < 2; ++i) {  // the second finds it there
    posix_spawn_file_actions_t a;
    MUST(!posix_spawn_file_actions_init(&a));
    MUST(!posix_spawn_file_actions_addopen(&a, 40, in("made"), O_CREAT | (i ? O_RDONLY : O_WRONLY), 0640));
    CHECK(!spawned(&a, 0, "nothing", 0), "a program with a file made for it");
  }
  close(open(in("read"), O_CREAT | O_RDONLY, 0640));
  close(open(in("read"), O_CREAT | O_RDONLY, 0640));
  CHECK(open(dir, O_CREAT | O_WRONLY, 0640) < 0 && errno == EISDIR, "a directory opened to be made");
  MUST(!symlink("aim", in("link")));
  int fd = open(in("link"), O_CREAT | O_WRONLY, 0640);
  CHECK(fd >= 0 && !access(in("aim"), F_OK), "a file made through a link");
  close(fd);
}
static void check_spawned_file(int fd) {
  by_child(spawned_file);
  collect(fd);
  int made = 0, read = 0;
  for (int i = 0; i < nevents; ++i) {
    made += events[i].type == CREATE_FILE && is(&events[i].f[0], "made");
    read += events[i].type == CREATE_FILE && is(&events[i].f[0], "read");
  }
  CHECK(made == 1 && read == 1, "%d and %d events of a file made once", made, read);
  MUST(!unlink(in("made")) && !unlink(in("read")) && !unlink(in("link")) && !unlink(in("aim")));
  collect(fd);
}

static double now_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}
static volatile sig_atomic_t stop;
static void on_signal(int sig) { stop = sig; }

enum { BENCH_FILES = 2000, BENCH_CALLS = 7 };
// Times each call into best, in microseconds for all the files: 0, or a line that failed.
static int bench_rounds(const char *where, char (*a)[PATH_MAX], char (*b)[PATH_MAX], double *best) {
  for (int round = 0; round < 7; ++round) {
    double t[BENCH_CALLS + 1];
    struct stat st;
    t[0] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) {
      int fd = open(a[i], O_CREAT | O_EXCL | O_WRONLY, 0600);
      if (fd < 0 || close(fd) || stop) return __LINE__;
    }
    t[1] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) {
      int fd = open(a[i], O_CREAT | O_WRONLY, 0600);
      if (fd < 0 || close(fd) || stop) return __LINE__;
    }
    t[2] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) if (rename(a[i], b[i]) || stop) return __LINE__;
    t[3] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) if (unlink(b[i]) || stop) return __LINE__;
    t[4] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) if (mkdir(a[i], 0700) || stop) return __LINE__;
    t[5] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) if (rmdir(a[i]) || stop) return __LINE__;
    t[6] = now_us();
    for (int i = 0; i < BENCH_FILES; ++i) if (stat(where, &st) || stop) return __LINE__;
    t[7] = now_us();
    for (int k = 0; k < BENCH_CALLS; ++k) if (t[k + 1] - t[k] < best[k]) best[k] = t[k + 1] - t[k];
  }
  return 0;
}
static int bench(const char *where) {
  static char a[BENCH_FILES][PATH_MAX], b[BENCH_FILES][PATH_MAX];
  static const char *names[BENCH_CALLS] = {"create", "reopen", "rename", "unlink", "mkdir", "rmdir", "stat"};
  double best[BENCH_CALLS] = {1e18, 1e18, 1e18, 1e18, 1e18, 1e18, 1e18};
  char own[PATH_MAX];
  int n = snprintf(own, sizeof own, "%s/fsevents-bench.XXXXXX", where);
  if (n < 0 || n > PATH_MAX - 16) { puts("FAIL: the path is too long"); return 1; }
  if (!mkdtemp(own)) { printf("FAIL: %s: %s\n", own, strerror(errno)); return 1; }
  for (int i = 0; i < BENCH_FILES; ++i) {
    snprintf(a[i], sizeof a[i], "%s/%d", own, i);  // these fit: n left them room
    snprintf(b[i], sizeof b[i], "%s/%d.new", own, i);
  }
  int line = bench_rounds(own, a, b, best), error = errno;
  if (line) {  // what a round cut short left: only these names, in the directory made here
    for (int i = 0; i < BENCH_FILES; ++i) { unlink(a[i]); unlink(b[i]); rmdir(a[i]); }
    if (stop) printf("FAIL: stopped by signal %d\n", (int)stop);
    else printf("FAIL line %d: %s\n", line, strerror(error));
  }
  if (rmdir(own)) { printf("FAIL: %s is left: %s\n", own, strerror(errno)); return 1; }
  if (line) return 1;
  for (int k = 0; k < BENCH_CALLS; ++k) printf("%-7s %7.2f us\n", names[k], best[k] / BENCH_FILES);
  return 0;
}
static int bench_main(const char *where, int watched) {
  pid_t reader = 0;
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  signal(SIGHUP, on_signal);
  if (watched) {
    MUST((device = open("/dev/fsevents", O_RDONLY)) >= 0);
    int fd = watch_all(0);
    MUST(fd >= 0 && !ioctl(fd, WANT_COMPACT) && (reader = fork()) >= 0);
    if (!reader) {
      static char buf[65536];
      signal(SIGINT, SIG_DFL);
      signal(SIGTERM, SIG_DFL);
      signal(SIGHUP, SIG_DFL);
      alarm(300);  // should nobody be left to end it
      while (read(fd, buf, sizeof buf) > 0) {}
      _exit(1);
    }
    close(fd);
  }
  int failed = bench(where);
  if (reader) {
    int status;
    if (waitpid(reader, &status, WNOHANG)) { puts("FAIL: the watcher's reader ended early"); failed = 1; }
    else { kill(reader, SIGKILL); waitpid(reader, &status, 0); }
  }
  if (!failed) puts("done");
  return failed;
}

// An iOS guest: the watchers there are idle.
static int check_idle(void) {
  int fd = watch_all(0), n = 0, many[16];
  MUST(fd >= 0);
  uint64_t id = 1;
  char small[2047];
  CHECK(!ioctl(fd, WANT_COMPACT) && ioctl(fd, _IO('s', 199)) < 0, "a watcher's ioctls");
  CHECK(read(fd, small, sizeof small) < 0 && errno == EINVAL, "a read with too little room");
  int copy = dup(fd);
  close(fd);
  by_child(two);
  CHECK(!readable(copy, 500), "a watcher hears of changes, which this test is then to check on iOS too");
  CHECK(!ioctl(copy, GET_CURRENT_ID, &id) && !id, "the id with no event: %llu", id);
  while (n < 16 && (many[n] = watch_all(0)) >= 0) ++n;
  CHECK(n < 16 && errno == ENOSPC, "watchers end: %d", n);
  for (int i = 0; i < n; ++i) CHECK(!readable(many[i], 0), "one too many makes watcher %d readable", i);
  while (n) close(many[--n]);
  fd = watch_all(0);
  CHECK(fd >= 0, "a closed watcher's place is free");
  close(fd);
  close(copy);
  MUST(!rmdir(dir));
  if (failures) { printf("%d failed\n", failures); return 1; }
  puts("idle watchers (iOS): ok");
  puts("done");
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 2 && !strcmp(argv[1], "bench")) {
    int watched = argc == 4 && !strcmp(argv[3], "watched");
    if (argc != 3 && !watched) { puts("usage: fsevents bench DIR [watched]"); return 1; }
    return bench_main(argv[2], watched);
  }
  if (argc == 3 && !strcmp(argv[1], "device")) return spawned_device(atoi(argv[2]));
  if (argc == 3 && !strcmp(argv[1], "nothing")) return 0;
  if (argc == 3 && !strcmp(argv[1], "exec")) {  // this program again, with a watcher kept
    int fd = atoi(argv[2]);
    uint64_t id = 0;
    return !readable(fd, 2000) || ioctl(fd, GET_CURRENT_ID, &id) || !id;
  }
  alarm(120);
  self = argv[0];
  if (geteuid()) { puts("FAIL: needs root"); return 1; }
  char base[PATH_MAX];  // without links, as an event names it: /tmp is one, elsewhere on iOS than on a Mac
  MUST(realpath(argc > 1 ? argv[1] : "/tmp", base));
  int length = snprintf(dir, sizeof dir, "%s/fsevents.XXXXXX", base);
  MUST(length > 0 && length < 512);  // the long paths below start from it
  MUST(mkdtemp(dir));
  struct statfs fs;
  MUST(!statfs(dir, &fs));
  // The volume's own name for it: a firmlinked path is under the Data volume's mount point.
  int on_data = !strcmp(fs.f_mntonname, "/System/Volumes/Data") && strncmp(dir, fs.f_mntonname, 20);
  snprintf(real, sizeof real, "%s%s", on_data ? fs.f_mntonname : "", dir);

  make("probe");
  links = !link(in("probe"), in("probe2"));
  MUST(!unlink(in("probe")) && (!links || !unlink(in("probe2"))));
  if (!links) puts("no hard links here: not tested");

  // Who may watch, and what a clone refuses.
  if (!seteuid(501)) {
    CHECK(open("/dev/fsevents", O_RDONLY) < 0 && errno == EPERM, "only root opens the device");
    MUST(!seteuid(0));
  }
  device = open("/dev/fsevents", O_RDONLY);
  MUST(device >= 0);
  // Told by the system, not by the SDK this was built with.
  idle = access("/System/Library/CoreServices/Finder.app", F_OK) != 0;
  // First, as any clone, even one that then fails, has this process and its children know watchers.
  by_child(receive_message);
  by_child(receive_port);
  check_spawned_device();
  puts("spawned and sent: ok");
  int8_t list[TYPES] = {0};
  CHECK(make_watcher(list, 0, 0) < 0 && errno == EINVAL, "a clone of no types");
  CHECK(make_watcher(list, 4097, 0) < 0 && errno == EINVAL, "a clone of too many");
  CHECK(make_watcher((int8_t *)8, 4, 0) < 0 && errno == EFAULT, "a list that is not there");
  struct clone_args nowhere = {list, TYPES, 0, NULL};
  CHECK(ioctl(device, CLONE, &nowhere) < 0, "nowhere to put the descriptor");
  int null = open("/dev/null", O_RDONLY), out;
  struct clone_args args = {list, TYPES, 0, &out};
  CHECK(ioctl(null, CLONE, &args) < 0 && ioctl(null, WANT_COMPACT) < 0, "a descriptor that is not the device's");
  close(null);
  int device2 = dup(device);
  close(device);
  device = device2;  // a duplicate is the device too
  if (idle) return check_idle();

  int all = watch_all(0), plain = watch_all(0);
  memset(list, 0, sizeof list);
  list[DELETE] = 1;
  int only = make_watcher(list, TYPES, 0);
  MUST(all >= 0 && plain >= 0 && only >= 0);
  CHECK(!(fcntl(all, F_GETFD) & FD_CLOEXEC), "a watcher is not close-on-exec");
  CHECK(!ioctl(all, WANT_COMPACT) && ioctl(all, _IO('s', 199)) < 0, "a watcher's ioctls");
  uint64_t id = 1;
  char small[2047];
  CHECK(read(all, small, sizeof small) < 0 && errno == EINVAL, "a read with too little room");

  // On a Mac the events of the types not made here come too, and are left out by collect.
  pid_t pid = by_child(changes);
  check_changes(all, pid, 1, fs.f_fsid.val[0]);
  CHECK(!ioctl(all, GET_CURRENT_ID, &id) && nevents && id >= events[nevents - 1].time, "the id is the newest event's");
  check_changes(plain, pid, 0, fs.f_fsid.val[0]);
  collect(only);
  CHECK(nevents == 6 + links, "%d deletions of %d", nevents, 6 + links);
  for (int i = 0; i < nevents; ++i) CHECK(events[i].type == DELETE, "a type not asked for: %d", events[i].type);
  puts("changes: ok");

  // A device whose events are not wanted.
  dev_t dev = fs.f_fsid.val[0];
  struct filter_args filter = {1, &dev};
  CHECK(!ioctl(all, DEVICE_FILTER, &filter), "a device filter");
  by_child(two);
  collect(all);
  CHECK(!nevents, "%d events of a device left out", nevents);
  filter.count = 257;
  CHECK(ioctl(all, DEVICE_FILTER, &filter) < 0 && errno == EINVAL, "too many devices");
  filter.count = 1;
  filter.devices = (dev_t *)8;
  CHECK(ioctl(all, DEVICE_FILTER, &filter) < 0 && errno == EFAULT, "devices that are not there");
  filter.count = 0;
  CHECK(!ioctl(all, DEVICE_FILTER, &filter), "no filter again");
  by_child(two);
  collect(all);
  CHECK(nevents == 2, "%d events of 2", nevents);
  puts("filter: ok");

  check_spawned_file(all);
  check_reads();
  collect(plain);
  collect(only);
  collect(all);
  puts("files and reads: ok");

  // One watcher under several numbers, in several processes.
  int copy = dup(all);
  close(all);
  by_child(two);
  collect(copy);
  CHECK(nevents == 2, "%d events of 2 through a duplicate", nevents);
  int kq = kqueue();
  struct kevent ev;
  EV_SET(&ev, copy, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, NULL);
  MUST(!kevent(kq, &ev, 1, NULL, 0, NULL));
  by_child(two);
  struct timespec wait = {2, 0};
  CHECK(kevent(kq, NULL, 0, &ev, 1, &wait) == 1 && ev.ident == (uintptr_t)copy, "a kqueue tells of events");
  pid = fork();
  MUST(pid >= 0);
  if (!pid) {
    char number[16];
    snprintf(number, sizeof number, "%d", copy);
    execl(argv[0], argv[0], "exec", number, NULL);
    _exit(9);
  }
  int status;
  MUST(waitpid(pid, &status, 0) == pid);
  CHECK(status == 0, "a watcher kept through fork and exec: %#x", status);
  collect(copy);
  CHECK(nevents == 2, "what a child looked at is there to read");
  // Read from half-way: the event after is told of again.
  by_child(burst);
  char part[2048];
  CHECK(kevent(kq, NULL, 0, &ev, 1, &wait) == 1 && read(copy, part, sizeof part) > 0, "a short read");
  by_child(two);
  CHECK(kevent(kq, NULL, 0, &ev, 1, &wait) == 1, "a kqueue tells of what a short read left");
  collect(copy);
  // A read that waits.
  pid = fork();
  MUST(pid >= 0);
  if (!pid) { usleep(200000); two(); _exit(0); }
  char big[4096];
  CHECK(read(copy, big, sizeof big) > 10, "a read waits for an event");
  MUST(waitpid(pid, &status, 0) == pid);
  collect(copy);
  puts("descriptors: ok");

  // Too slow a watcher is told so, first, and goes on.
  int slow = watch_all(8);
  MUST(slow >= 0);
  by_child(burst);
  collect(slow);
  CHECK(ndropped >= 1 && nevents <= 7, "%d events and %d dropped records from a queue of 8", nevents, ndropped);
  by_child(two);
  collect(slow);
  CHECK(nevents == 2 && !ndropped, "%d events and %d dropped after it caught up", nevents, ndropped);
  collect(copy);
  CHECK(nevents == 82 && !ndropped, "%d events of 82, %d dropped, in a queue with room", nevents, ndropped);
  close(slow);
  puts("overflow: ok");

  // As many as there can be, and again once they are closed.
  int many[16], n = 0;
  memset(list, 0, sizeof list);
  while (n < 16 && (many[n] = make_watcher(list, TYPES, 0)) >= 0) ++n;
  CHECK(n < 16 && errno == ENOSPC, "watchers end: %d", n);
  for (int i = 0; i < n; ++i) CHECK(!readable(many[i], 0), "one too many makes watcher %d readable", i);
  while (n) close(many[--n]);
  int again = watch_all(0);
  CHECK(again >= 0, "a closed watcher's place is free");
  close(again);
  pthread_t threads[4];
  int failed[4] = {0};
  for (int i = 0; i < 4; ++i) MUST(!pthread_create(&threads[i], NULL, churn, &failed[i]));
  by_child(burst);
  for (int i = 0; i < 4; ++i) { pthread_join(threads[i], NULL); CHECK(!failed[i], "a clone: %s", strerror(failed[i])); }
  collect(copy);
  CHECK(nevents == 80 && !ndropped, "%d events of 80 while others come and go", nevents);
  puts("watchers: ok");

  // A path past what an event holds names a directory above it.
  char deep[201];
  memset(deep, 'q', 200);
  deep[200] = 0;
  int at = open(dir, O_RDONLY), depth = 0;
  for (; depth < 6; ++depth) {
    MUST(!mkdirat(at, deep, 0755));
    int next = openat(at, deep, O_RDONLY);
    MUST(next >= 0 && !fchdir(next));
    close(at);
    at = next;
  }
  collect(copy);
  CHECK(nevents == depth, "%d events of %d directories", nevents, depth);
  for (int i = 0; i < nevents; ++i) CHECK(strlen(events[i].f[0].path) < 1024, "a path of %zu", strlen(events[i].f[0].path));
  for (; depth > 0; --depth) MUST(!chdir("..") && !rmdir(deep));
  close(at);
  collect(copy);
  puts("long paths: ok");

  close(copy);
  close(plain);
  close(only);
  MUST(!chdir("/") && !rmdir(dir));
  if (failures) { printf("%d failed\n", failures); return 1; }
  puts("done");
  return 0;
}
