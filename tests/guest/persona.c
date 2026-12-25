// SPDX-License-Identifier: GPL-3.0-or-later

// What a daemon does to act for a user's persona and to keep keychain items:
//  - a voucher with a persona (bank attribute), adopted through libdispatch, makes that
//    the thread's current persona, and dropping it gives the process's back;
//  - a key wrapped by the keybag (AppleKeyStore) unwraps to the same key, and only as
//    the class it was wrapped for.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

kern_return_t mach_voucher_attr_command(mach_voucher_t, mach_voucher_attr_key_t, mach_voucher_attr_command_t,
                                        mach_voucher_attr_content_t, mach_voucher_attr_content_size_t,
                                        mach_voucher_attr_content_t, mach_voucher_attr_content_size_t*);
typedef struct voucher_s* voucher_t;
voucher_t voucher_copy_with_persona_mach_voucher(mach_voucher_t);
voucher_t voucher_adopt(voucher_t);
uid_t voucher_get_current_persona(void);
int sandbox_container_path_for_pid(pid_t, char* buffer, size_t size);
int _sandbox_in_a_container(void);
int sandbox_check(pid_t pid, const char* operation, int type, ...);
int sandbox_init_with_parameters(const char* profile, uint64_t flags, const char* const parameters[], char** errorbuf);
char* sandbox_extension_issue_file(const char* ext_class, const char* path, uint32_t flags);
int64_t sandbox_extension_consume(const char* extension_token);
int sandbox_extension_release(int64_t extension_handle);
extern int __mac_syscall(const char* policy, int call, void* arg);

// The raw Sandbox call 2 argument block used by libSystem's sandbox_check and by callers
// that invoke the syscall directly: {result*, pid, operation, filter, pad, filter_arg, flags}.
struct sb_check_args {
  uint64_t* result;
  int64_t pid;
  const char* operation;
  uint32_t filter;
  uint32_t pad;
  const char* path;
  uint64_t flags;
};
static int raw_sandbox_check(const char* op, const char* path, uint64_t* result) {
  struct sb_check_args a = {};
  a.result = result;
  a.pid = getpid();
  a.operation = op;
  a.filter = 1;  // SANDBOX_FILTER_PATH
  a.path = path;
  errno = 0;
  return __mac_syscall("Sandbox", 2, &a);
}

static mach_voucher_t persona_voucher(uint32_t persona) {
  struct {
    mach_voucher_attr_recipe_data_t r;
    struct { uint32_t persona_id; uint64_t unique_pid; } info;
  } recipe = {{.key = MACH_VOUCHER_ATTR_KEY_BANK, .command = 611 /*BANK_MODIFY_PERSONA*/, .content_size = 16},
              {persona, 0}};
  mach_voucher_t kv = MACH_VOUCHER_NULL;
  kern_return_t kr = host_create_mach_voucher(mach_host_self(), (mach_voucher_attr_raw_recipe_array_t)&recipe,
                                              sizeof recipe, &kv);
  return kr ? MACH_VOUCHER_NULL : kv;
}

int main(int argc, char** argv) {
  if (argc >= 3 && strcmp(argv[1], "--check-container") == 0) {
    char cpath[1024] = {};
    int r = sandbox_container_path_for_pid(getpid(), cpath, sizeof cpath);
    int in_c = _sandbox_in_a_container();
    if (r != 0 || in_c != 1 || strcmp(cpath, argv[2]) != 0) return 1;
    // A container known only from the environment is not an expected one (call 0x43).
    uint64_t first = 1, second = 1, answers[2] = {(uint64_t)&first, (uint64_t)&second};
    if (__mac_syscall("Sandbox", 0x43, answers) != 0 || first != 0 || second != 0) return 17;
    if (argc < 6) return 0;

    // Root inside a container is not subject to the app sandbox: the same /Applications
    // probe that is denied below for the non-root app must succeed here.
    uint64_t root_capped_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/Applications/Cydia.app/Cydia",
                          &root_capped_result) != 0 ||
        errno != 0 || root_capped_result != 0) return 25;

    // Drop to non-root mobile UID to verify cross-app container isolation and HMAC extensions.
    if (seteuid(501) != 0) return 2;
    const char* other = argv[3];
    const char* ro_tok = argv[4];
    const char* parent_tok = argv[5];

    // Forged unsigned token and wrong-PID targeted token must both fail with EINVAL.
    const char* forged =
        "0000000000000000000000000000000000000000000000000000000000000000;"
        "00;00000000;00000000;00000000;000000000000001a;com.apple.app-sandbox.read-write;01;0;/private/var/Keychains";
    errno = 0;
    if (sandbox_extension_consume(forged) != -1 || errno != EINVAL) return 3;
    errno = 0;
    if (sandbox_extension_consume(parent_tok) != -1 || errno != EINVAL) return 4;

    // Unprivileged containerized app cannot overwrite container paths (call 0x42) or issue
    // com.apple.sandbox.container tokens (call 5).
    uint64_t set_args[3] = {(uint64_t)getpid(), 0, (uint64_t)other};
    errno = 0;
    if (__mac_syscall("Sandbox", 0x42, set_args) != -1 || errno != EPERM) return 5;
    char out_tok[2048] = {};
    uint64_t issue_args[7] = {(uint64_t)"com.apple.sandbox.container", 0, (uint64_t)other, 0,
                              (uint64_t)out_tok, (uint64_t)getpid(), 0};
    errno = 0;
    if (__mac_syscall("Sandbox", 5, issue_args) != -1 || errno != EPERM) return 6;

    // Direct access to another app's container or /private/var/Keychains is denied with EPERM.
    char other_file[512];
    snprintf(other_file, sizeof other_file, "%s/secret.txt", other);
    struct stat st;
    errno = 0;
    if (open(other_file, O_RDONLY) != -1 || errno != EPERM) return 7;
    errno = 0;
    if (stat(other_file, &st) != -1 || errno != EPERM) return 8;
    errno = 0;
    if (stat("/private/var/Keychains", &st) != -1 || errno != EPERM) return 9;
    if (sandbox_check(getpid(), "file-read-data", 1 /*SANDBOX_FILTER_PATH*/, other_file) != 1) return 10;

    // Consuming a valid HMAC-signed read-only extension permits read but still denies write;
    // releasing the handle revokes read again and rejects double-release.
    int64_t h = sandbox_extension_consume(ro_tok);
    if (h <= 0) return 11;
    if (sandbox_check(getpid(), "file-read-data", 1, other_file) != 0) return 12;
    if (sandbox_check(getpid(), "file-write-data", 1, other_file) != 1) return 13;
    if (sandbox_extension_release(h) != 0) return 14;
    errno = 0;
    if (sandbox_extension_release(h) != -1 || errno != ENOENT) return 15;
    if (sandbox_check(getpid(), "file-read-data", 1, other_file) != 1) return 16;

    // file-test-existence is a known path-filtered operation: allowed paths answer
    // result=0. A denied /Applications probe surfaces as an error from the mac syscall
    // and leaves the caller's result word untouched (Microsoft Authenticator probes
    // /Applications/Cydia.app/Cydia this way on startup); other denied paths keep the
    // result-word convention (result=1, no error) as measured on XNU.
    uint64_t sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/etc/passwd", &sb_result) != 0 ||
        errno != 0 || sb_result != 0) return 17;
    sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", argv[2], &sb_result) != 0 || errno != 0 ||
        sb_result != 0) return 18;
    sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/Applications/Cydia.app/Cydia", &sb_result) != -1 ||
        errno != EPERM || sb_result != 0xdeadbeefULL) return 19;
    // A failed path::resolve leaves the original spelling, while the evaluator normalizes:
    // the syscall response must use the same normalized path as policy evaluation.
    sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/missing/../Applications/example", &sb_result) != -1 ||
        errno != EPERM || sb_result != 0xdeadbeefULL) return 26;
    sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/Applications/../etc/passwd", &sb_result) != 0 ||
        errno != 0 || sb_result != 0) return 27;
    sb_result = 0xdeadbeefULL;
    if (raw_sandbox_check("file-test-existence", "/./Applications/Cydia.app/Cydia", &sb_result) != -1 ||
        errno != EPERM || sb_result != 0xdeadbeefULL) return 28;
    const char* denied_paths[] = {"/private/var/Keychains", other_file};
    for (size_t i = 0; i < sizeof denied_paths / sizeof denied_paths[0]; ++i) {
      sb_result = 0xdeadbeefULL;
      if (raw_sandbox_check("file-test-existence", denied_paths[i], &sb_result) != 0 ||
          errno != 0 || sb_result != 1) return 20 + (int)i;
    }
    // The /Applications denial is specific to file-test-existence probes. Other file
    // operations under /Applications keep their result-word semantics (an iOS app sandbox
    // also checks paths like /Applications/Xcode.app/... with file-read-data, and denying
    // them sends callers down the wrong branch).
    const char* apps_read_paths[] = {"/Applications/Cydia.app/Cydia",
                                     "/Applications/Xcode.app/Contents/MacOS/Xcode"};
    for (size_t i = 0; i < sizeof apps_read_paths / sizeof apps_read_paths[0]; ++i) {
      sb_result = 0xdeadbeefULL;
      if (raw_sandbox_check("file-read-data", apps_read_paths[i], &sb_result) != 0 ||
          errno != 0 || sb_result != 0) return 22 + (int)i;
    }
    errno = 0;
    if (sandbox_check(getpid(), "file-test-existence", 1, "/Applications/Cydia.app/Cydia") != -1 ||
        errno != EPERM) return 24;
    return 0;
  }
  int bad = 0;
  // kpersona_info v2 layout as in kernel/bsd_misc.cpp. UserManagement
  // reuses the preallocated mobile persona when looking up UID 501.
  int (*lookup)(uid_t, void*) = dlsym(RTLD_DEFAULT, "kpersona_info");
  int (*find)(const char*, uid_t, uid_t*, size_t*) = dlsym(RTLD_DEFAULT, "kpersona_find");
  int (*find_by_type)(int, uid_t*, size_t*) = dlsym(RTLD_DEFAULT, "kpersona_find_by_type");
  uint32_t info[87] = {2};
  bad += !lookup || lookup(1000, info) != 0 || info[86] != 501 ||
         strcmp((const char*)info + 88, "FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5") != 0;
  {
    uid_t ids[8] = {};
    size_t n = 8;
    int r_name = find ? find("FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5", (uid_t)-1, ids, &n) : -1;
    int ok_name = r_name == 1 && n == 1 && ids[0] == 1000;
    n = 8;
    int r_id = find ? find(NULL, 1000, ids, &n) : -1;
    int ok_id = r_id == 1 && n == 1 && ids[0] == 1000;
    n = 8;
    errno = 0;
    int r_miss = find ? find("00000000-0000-0000-0000-000000000000", (uid_t)-1, ids, &n) : 0;
    int ok_miss = r_miss == -1 && errno == ESRCH && n == 0;
    n = 8;
    errno = 0;
    int r_none = find ? find(NULL, (uid_t)-1, ids, &n) : 0;
    int ok_none = r_none == -1 && errno == EINVAL && n == 0;
    n = 8;
    int r_def = find_by_type ? find_by_type(5 /*PERSONA_DEFAULT*/, ids, &n) : -1;
    int ok_def = r_def == 1 && n == 1 && ids[0] == 1000;
    n = 8;
    int r_proxy = find_by_type ? find_by_type(6 /*PERSONA_SYSTEM_PROXY*/, ids, &n) : -1;
    int ok_proxy = r_proxy == 1 && n == 1 && ids[0] == 1001;
    n = 8;
    errno = 0;
    int r_absent = find_by_type ? find_by_type(1 /*PERSONA_GUEST*/, ids, &n) : 0;
    int ok_absent = r_absent == -1 && errno == ESRCH && n == 0;
    n = 8;
    errno = 0;
    int r_badtype = find_by_type ? find_by_type(99, ids, &n) : 0;
    int ok_badtype = r_badtype == -1 && errno == EINVAL && n == 0;
    printf("kpersona_find: name=%d id=%d miss=%d none=%d def=%d proxy=%d absent=%d badtype=%d\n",
           ok_name, ok_id, ok_miss, ok_none, ok_def, ok_proxy, ok_absent, ok_badtype);
    bad += !(ok_name && ok_id && ok_miss && ok_none && ok_def && ok_proxy && ok_absent && ok_badtype);
  }
  uid_t mine = voucher_get_current_persona();
  enum { kOther = 1001 };
  mach_voucher_t kv = persona_voucher(kOther);
  uint32_t id = 0;
  mach_voucher_attr_content_size_t size = sizeof id;
  kern_return_t kr = kv ? mach_voucher_attr_command(kv, MACH_VOUCHER_ATTR_KEY_BANK, 3 /*BANK_PERSONA_ID*/, NULL, 0,
                                                    (mach_voucher_attr_content_t)&id, &size) : KERN_FAILURE;
  printf("persona voucher: %s, its persona %u (kr %d)\n", kv ? "made" : "null", id, kr);
  bad += !kv || kr || id != kOther;

  // Vouchers travel across Mach IPC (direct mach_msg and EVFILT_MACHPORT) when MACH_RCV_VOUCHER
  // is set, and are stripped otherwise; non-voucher ports fail with MACH_SEND_INVALID_VOUCHER.
  {
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t pr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    if (!pr) pr = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    struct {
      mach_msg_header_t hdr;
      mach_msg_max_trailer_t tr;
    } msg = {};
    int ipc_ok = pr == KERN_SUCCESS && kv != MACH_VOUCHER_NULL;
    if (ipc_ok) {
      msg.hdr.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, MACH_MSG_TYPE_COPY_SEND, 0);
      msg.hdr.msgh_size = sizeof(mach_msg_header_t);
      msg.hdr.msgh_remote_port = port;
      msg.hdr.msgh_voucher_port = kv;
      msg.hdr.msgh_id = 0x4242;
      kern_return_t sr = mach_msg(&msg.hdr, MACH_SEND_MSG, sizeof(mach_msg_header_t), 0,
                                  MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
      memset(&msg, 0, sizeof msg);
      kern_return_t rr = mach_msg(&msg.hdr, MACH_RCV_MSG | MACH_RCV_VOUCHER, 0, sizeof msg,
                                  port, 1000, MACH_PORT_NULL);
      mach_voucher_t got_v = msg.hdr.msgh_voucher_port;
      uint32_t got_id = 0;
      mach_voucher_attr_content_size_t got_sz = sizeof got_id;
      kern_return_t cr = got_v ? mach_voucher_attr_command(got_v, MACH_VOUCHER_ATTR_KEY_BANK, 3, NULL, 0,
                                                           (mach_voucher_attr_content_t)&got_id, &got_sz)
                               : KERN_FAILURE;
      voucher_t rv = got_v ? voucher_copy_with_persona_mach_voucher(got_v) : NULL;
      voucher_t prev = voucher_adopt(rv);
      uid_t r_during = voucher_get_current_persona();
      voucher_adopt(prev);
      if (got_v) mach_port_deallocate(mach_task_self(), got_v);
      ipc_ok &= sr == KERN_SUCCESS && rr == KERN_SUCCESS &&
                MACH_MSGH_BITS_VOUCHER(msg.hdr.msgh_bits) == MACH_MSG_TYPE_PORT_SEND &&
                got_v != MACH_PORT_NULL && cr == KERN_SUCCESS && got_id == kOther && r_during == kOther;

      // Without MACH_RCV_VOUCHER, msgh_voucher_port is cleared.
      memset(&msg, 0, sizeof msg);
      msg.hdr.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, MACH_MSG_TYPE_COPY_SEND, 0);
      msg.hdr.msgh_size = sizeof(mach_msg_header_t);
      msg.hdr.msgh_remote_port = port;
      msg.hdr.msgh_voucher_port = kv;
      msg.hdr.msgh_id = 0x4243;
      sr = mach_msg(&msg.hdr, MACH_SEND_MSG, sizeof(mach_msg_header_t), 0,
                    MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
      memset(&msg, 0, sizeof msg);
      rr = mach_msg(&msg.hdr, MACH_RCV_MSG, 0, sizeof msg, port, 1000, MACH_PORT_NULL);
      ipc_ok &= sr == KERN_SUCCESS && rr == KERN_SUCCESS &&
                MACH_MSGH_BITS_VOUCHER(msg.hdr.msgh_bits) == 0 && msg.hdr.msgh_voucher_port == MACH_PORT_NULL;

      // Non-voucher port rejected with MACH_SEND_INVALID_VOUCHER.
      memset(&msg, 0, sizeof msg);
      msg.hdr.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, MACH_MSG_TYPE_COPY_SEND, 0);
      msg.hdr.msgh_size = sizeof(mach_msg_header_t);
      msg.hdr.msgh_remote_port = port;
      msg.hdr.msgh_voucher_port = port;
      sr = mach_msg(&msg.hdr, MACH_SEND_MSG, sizeof(mach_msg_header_t), 0,
                    MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
      ipc_ok &= sr == MACH_SEND_INVALID_VOUCHER;

      // EVFILT_MACHPORT with MACH_RCV_MSG | MACH_RCV_VOUCHER (libdispatch / libxpc receive path).
      int kq = kqueue();
      mach_voucher_t move_kv = persona_voucher(kOther);
      memset(&msg, 0, sizeof msg);
      msg.hdr.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, MACH_MSG_TYPE_MOVE_SEND, 0);
      msg.hdr.msgh_size = sizeof(mach_msg_header_t);
      msg.hdr.msgh_remote_port = port;
      msg.hdr.msgh_voucher_port = move_kv;
      msg.hdr.msgh_id = 0x4244;
      sr = move_kv ? mach_msg(&msg.hdr, MACH_SEND_MSG, sizeof(mach_msg_header_t), 0,
                              MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL)
                   : KERN_FAILURE;
      memset(&msg, 0, sizeof msg);
      struct kevent64_s kev = {
          .ident = port,
          .filter = EVFILT_MACHPORT,
          .flags = EV_ADD | EV_ONESHOT,
          .fflags = MACH_RCV_MSG | MACH_RCV_VOUCHER,
          .ext = {(uint64_t)&msg, sizeof msg},
      };
      struct timespec ts = {1, 0};
      int kn = kq >= 0 ? kevent64(kq, &kev, 1, &kev, 1, 0, &ts) : -1;
      mach_voucher_t kv_kev = msg.hdr.msgh_voucher_port;
      voucher_t kv_obj = kv_kev ? voucher_copy_with_persona_mach_voucher(kv_kev) : NULL;
      prev = voucher_adopt(kv_obj);
      uid_t k_during = voucher_get_current_persona();
      voucher_adopt(prev);
      if (kv_kev) mach_port_deallocate(mach_task_self(), kv_kev);
      if (kq >= 0) close(kq);
      ipc_ok &= sr == KERN_SUCCESS && kn == 1 && kev.fflags == MACH_MSG_SUCCESS &&
                MACH_MSGH_BITS_VOUCHER(msg.hdr.msgh_bits) == MACH_MSG_TYPE_PORT_SEND &&
                kv_kev != MACH_PORT_NULL && k_during == kOther;
    }
    if (port) mach_port_destruct(mach_task_self(), port, -1, 0);
    printf("voucher over IPC (mach_msg + EVFILT_MACHPORT): %s\n", ipc_ok ? "ok" : "FAIL");
    bad += !ipc_ok;
  }

  // As UserManagement does it: the task's own voucher first (mach_voucher_persona_self),
  // then one for the other persona made from it.
  mach_voucher_attr_recipe_data_t self_recipe[2] = {
      {.key = MACH_VOUCHER_ATTR_KEY_BANK, .command = 610 /*BANK_CREATE*/},
      {.key = MACH_VOUCHER_ATTR_KEY_BANK, .command = MACH_VOUCHER_ATTR_SEND_PREPROCESS}};
  mach_voucher_t self_kv = MACH_VOUCHER_NULL;
  host_create_mach_voucher(mach_host_self(), (mach_voucher_attr_raw_recipe_array_t)self_recipe, sizeof self_recipe,
                           &self_kv);
  printf("the task's own voucher: %s\n", self_kv ? "made" : "null");
  bad += !self_kv;

  voucher_t v = voucher_copy_with_persona_mach_voucher(kv);
  int (*kget)(uid_t*) = dlsym(RTLD_DEFAULT, "kpersona_get");
  int (*kpidinfo)(pid_t, void*) = dlsym(RTLD_DEFAULT, "kpersona_pidinfo");
  kern_return_t (*thr_get_v)(mach_port_t, uint32_t, mach_voucher_t*) =
      dlsym(RTLD_DEFAULT, "thread_get_mach_voucher");
  kern_return_t (*thr_set_v)(mach_port_t, mach_voucher_t) =
      dlsym(RTLD_DEFAULT, "thread_set_mach_voucher");
  kern_return_t (*thr_swap_v)(mach_port_t, mach_voucher_t, mach_voucher_t*) =
      dlsym(RTLD_DEFAULT, "thread_swap_mach_voucher");
  int (*raw_syscall)(int, ...) = dlsym(RTLD_DEFAULT, "syscall");
  mach_port_t self_thr = mach_thread_self();
  uid_t kbefore = (uid_t)-1, kduring = (uid_t)-1, kafter = (uid_t)-1;
  errno = 0;
  int r_kbefore = kget ? kget(&kbefore) : -2;
  int e_kbefore = errno;
  uint32_t pinfo_before[87] = {2};
  errno = 0;
  int r_pbefore = kpidinfo ? kpidinfo(getpid(), pinfo_before) : -2;

  voucher_t before = voucher_adopt(v);
  uid_t during = voucher_get_current_persona();
  errno = 0;
  int r_kduring = kget ? kget(&kduring) : -2;
  uint32_t info0[87] = {2};
  int r_info0 = lookup ? lookup(0, info0) : -2;
  uint32_t pinfo_during[87] = {2};
  errno = 0;
  int r_pduring = kpidinfo ? kpidinfo(getpid(), pinfo_during) : -2;
  mach_voucher_t tv = MACH_VOUCHER_NULL;
  kern_return_t kr_tget = thr_get_v ? thr_get_v(self_thr, 0, &tv) : KERN_FAILURE;
  uint32_t tv_persona = 0;
  mach_voucher_attr_content_size_t tv_sz = sizeof tv_persona;
  kern_return_t kr_tcmd =
      tv ? mach_voucher_attr_command(tv, MACH_VOUCHER_ATTR_KEY_BANK, 3 /*BANK_PERSONA_ID*/, NULL, 0,
                                     (mach_voucher_attr_content_t)&tv_persona, &tv_sz)
         : KERN_FAILURE;
  if (tv) mach_port_deallocate(mach_task_self(), tv);

  // Invalid voucher in bsdthread_ctl(SET_SELF) fails with ENOENT without clearing adopted voucher,
  // and combined invalid QoS + invalid voucher fails with EBADMSG (matching XNU).
  errno = 0;
  int r_badv = raw_syscall ? raw_syscall(478 /*bsdthread_ctl*/, 0x100L /*SET_SELF*/, 0L,
                                         (long)(uint32_t)MACH_PORT_DEAD, 0x02L /*VOUCHER*/)
                           : 0;
  int e_badv = errno;
  errno = 0;
  int r_both = raw_syscall ? raw_syscall(478, 0x100L, 0L, (long)(uint32_t)MACH_PORT_DEAD,
                                         0x01L /*QOS*/ | 0x02L /*VOUCHER*/)
                           : 0;
  int e_both = errno;
  uid_t kstill = (uid_t)-1;
  int r_kstill = kget ? kget(&kstill) : -2;

  voucher_adopt(before);
  uid_t after = voucher_get_current_persona();
  errno = 0;
  int r_kafter = kget ? kget(&kafter) : -2;
  int e_kafter = errno;
  mach_voucher_t tv_after = MACH_VOUCHER_NULL;
  kern_return_t kr_tget_after = thr_get_v ? thr_get_v(self_thr, 0, &tv_after) : KERN_FAILURE;
  if (tv_after) mach_port_deallocate(mach_task_self(), tv_after);

  // Direct thread_set_mach_voucher / thread_swap_mach_voucher checks.
  kern_return_t kr_tset = thr_set_v ? thr_set_v(self_thr, kv) : KERN_FAILURE;
  uid_t kset = (uid_t)-1;
  int r_kset = kget ? kget(&kset) : -2;
  mach_voucher_t swap_old = kv;
  kern_return_t kr_tswap = thr_swap_v ? thr_swap_v(self_thr, kv, &swap_old) : KERN_FAILURE;
  kern_return_t kr_tclr = thr_set_v ? thr_set_v(self_thr, MACH_VOUCHER_NULL) : KERN_FAILURE;
  mach_voucher_t tv_clr = MACH_VOUCHER_NULL;
  kern_return_t kr_tget_clr = thr_get_v ? thr_get_v(self_thr, 0, &tv_clr) : KERN_FAILURE;
  if (tv_clr) mach_port_deallocate(mach_task_self(), tv_clr);
  mach_port_deallocate(mach_task_self(), self_thr);

  // Workqueue worker can adopt and read back a thread voucher directly in the kernel
  // (deterministic WQOPS_THREAD_RETURN clearing across reuse is covered in workqtest.cpp).
  int wq_ok = 0;
  if (thr_set_v && thr_get_v) {
    dispatch_queue_t q = dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block int adopted_ok = 0;
    dispatch_async(q, ^{
      mach_port_t wt = mach_thread_self();
      kern_return_t kr_s = thr_set_v(wt, kv);
      mach_voucher_t vchk = MACH_VOUCHER_NULL;
      kern_return_t kr_g = thr_get_v(wt, 0, &vchk);
      uint32_t vp = 0;
      mach_voucher_attr_content_size_t vsz = sizeof vp;
      kern_return_t kr_c =
          vchk ? mach_voucher_attr_command(vchk, MACH_VOUCHER_ATTR_KEY_BANK, 3, NULL, 0,
                                           (mach_voucher_attr_content_t)&vp, &vsz)
               : KERN_FAILURE;
      if (vchk) mach_port_deallocate(mach_task_self(), vchk);
      kern_return_t kr_clr = thr_set_v(wt, MACH_VOUCHER_NULL);
      mach_voucher_t vclr = MACH_VOUCHER_NULL;
      kern_return_t kr_g2 = thr_get_v(wt, 0, &vclr);
      if (vclr) mach_port_deallocate(mach_task_self(), vclr);
      adopted_ok = kr_s == KERN_SUCCESS && kr_g == KERN_SUCCESS && vchk != MACH_VOUCHER_NULL &&
                   kr_c == KERN_SUCCESS && vp == kOther && kr_clr == KERN_SUCCESS &&
                   kr_g2 == KERN_SUCCESS && vclr == MACH_VOUCHER_NULL;
      mach_port_deallocate(mach_task_self(), wt);
      dispatch_semaphore_signal(sem);
    });
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    wq_ok = adopted_ok;
  }

  int adopt_kernel_ok =
      r_kduring == 0 && kduring == kOther &&
      r_info0 == 0 && info0[1] == kOther &&
      r_pduring == r_pbefore && (r_pbefore != 0 || pinfo_during[1] == pinfo_before[1]) &&
      kr_tget == KERN_SUCCESS && tv != MACH_VOUCHER_NULL && kr_tcmd == KERN_SUCCESS && tv_persona == kOther &&
      r_badv == -1 && e_badv == ENOENT && r_both == -1 && e_both == EBADMSG &&
      r_kstill == 0 && kstill == kOther &&
      r_kafter == r_kbefore && (r_kbefore == 0 ? kafter == kbefore : e_kafter == e_kbefore) &&
      kr_tget_after == KERN_SUCCESS &&
      kr_tset == KERN_SUCCESS && r_kset == 0 && kset == kOther &&
      kr_tswap == KERN_NOT_SUPPORTED &&
      kr_tclr == KERN_SUCCESS && kr_tget_clr == KERN_SUCCESS && tv_clr == MACH_VOUCHER_NULL &&
      wq_ok;
  printf("current persona: %u, with the voucher adopted %u, afterwards %u (kernel=%d)\n",
         mine, during, after, adopt_kernel_ok);
  bad += during != kOther || after != mine || !adopt_kernel_ok;

  io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleKeyStore"));
  io_connect_t conn = 0;
  IOServiceOpen(svc, mach_task_self(), 0, &conn);
  uint8_t key[32], wrapped[128], back[32];
  for (int i = 0; i < 32; ++i) key[i] = (uint8_t)(i * 7 + 1);
  uint64_t in[2] = {0 /*handle*/, 7 /*class*/}, cls = 0;
  uint32_t ncls = 1;
  size_t wlen = sizeof wrapped, blen = sizeof back;
  kr = IOConnectCallMethod(conn, 10, in, 2, key, sizeof key, &cls, &ncls, wrapped, &wlen);
  kern_return_t kr2 = IOConnectCallMethod(conn, 11, in, 2, wrapped, wlen, NULL, NULL, back, &blen);
  printf("key wrap: kr %#x, %zu bytes, class %llu; unwrap: kr %#x, %zu bytes, %s\n", kr, wlen, cls, kr2, blen,
         blen == 32 && !memcmp(key, back, 32) ? "same key" : "DIFFERENT");
  bad += kr || kr2 || wlen != 40 || blen != 32 || memcmp(key, back, 32);
  in[1] = 6;  // another class
  blen = sizeof back;
  kr2 = IOConnectCallMethod(conn, 11, in, 2, wrapped, wlen, NULL, NULL, back, &blen);
  printf("unwrap as another class: %s\n", kr2 ? "refused" : "accepted");
  bad += kr2 == 0;

  // Settings queries this MobileKeyBag API to see whether a passcode is set.
  void* mkb = dlopen("/System/Library/PrivateFrameworks/MobileKeyBag.framework/MobileKeyBag", RTLD_LAZY);
  int (*get_device_lock_state)(CFDictionaryRef) = mkb ? dlsym(mkb, "MKBGetDeviceLockState") : NULL;
  int lock_state = get_device_lock_state ? get_device_lock_state(NULL) : -1;
  printf("device lock state: %d\n", lock_state);
  bad += lock_state != 3;  // passcode disabled
  if (mkb) dlclose(mkb);

  // Uncontainerized process: sandbox_container_path_for_pid fails with ENOTSUP (matching
  // XNU) and _sandbox_in_a_container() is 0; a containerized child reports its container path.
  char path[1024];
  memset(path, 0xEE, sizeof path);
  errno = 0;
  int sr = sandbox_container_path_for_pid(getpid(), path, sizeof path);
  int se = errno;
  int in_c = _sandbox_in_a_container();
  printf("sandbox container path: ret %d errno %d in_container %d\n", sr, se, in_c);
  bad += sr != -1 || se != ENOTSUP || in_c != 0;
  {
    const char* want = "/private/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001";
    const char* other = "/private/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000002";
    char* ro_tok = sandbox_extension_issue_file("com.apple.app-sandbox.read", other, 0);
    char parent_tok[2048] = {};
    uint64_t issue_parent[7] = {(uint64_t)"com.apple.app-sandbox.read", 0, (uint64_t)other, 0,
                                (uint64_t)parent_tok, (uint64_t)getpid(), 0};
    int issued_parent = __mac_syscall("Sandbox", 5, issue_parent) == 0 && parent_tok[0] != '\0';
    char env_home[256];
    snprintf(env_home, sizeof env_home, "CFFIXED_USER_HOME=%s", want);
    char* cargv[] = {"/usr/local/bin/persona", "--check-container", (char*)want, (char*)other,
                     ro_tok ? ro_tok : (char*)"", parent_tok, NULL};
    char* cenvp[] = {env_home, NULL};
    pid_t cpid = 0;
    int sp = (ro_tok && issued_parent) ? posix_spawn(&cpid, cargv[0], NULL, NULL, cargv, cenvp) : -1;
    int wst = 0;
    int cok = (sp == 0 && waitpid(cpid, &wst, 0) == cpid && WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
    free(ro_tok);
    printf("containerized child: %s (exit %d)\n", cok ? "ok" : "FAIL", WIFEXITED(wst) ? WEXITSTATUS(wst) : -1);
    bad += !cok;

    // Canonical subject stability across issue and consume: a symlink retargeted after
    // issuance must keep the token bound to the original canonical path, not the new target.
    char alias_dir[] = "/tmp/sb_alias_XXXXXX";
    if (mkdtemp(alias_dir) != NULL) {
      char target_a[256], target_b[256], link_p[256];
      snprintf(target_a, sizeof target_a, "%s/a", alias_dir);
      snprintf(target_b, sizeof target_b, "%s/b", alias_dir);
      snprintf(link_p, sizeof link_p, "%s/link", alias_dir);
      mkdir(target_a, 0755);
      mkdir(target_b, 0755);
      int sym_ok = symlink(target_a, link_p) == 0;
      char* alias_tok = sym_ok ? sandbox_extension_issue_file("com.apple.app-sandbox.read", link_p, 0) : NULL;
      unlink(link_p);
      int retarget_ok = symlink(target_b, link_p) == 0;
      int has_a = alias_tok != NULL && strstr(alias_tok, target_a) != NULL &&
                  strstr(alias_tok, target_b) == NULL;
      int64_t ah = alias_tok ? sandbox_extension_consume(alias_tok) : -1;
      int rel_ok = ah > 0 && sandbox_extension_release(ah) == 0;
      free(alias_tok);
      unlink(link_p);
      rmdir(target_a);
      rmdir(target_b);
      rmdir(alias_dir);
      printf("alias-stable token: sym %d retarget %d has_canon_a %d consume_release %d\n",
             sym_ok, retarget_ok, has_a, rel_ok);
      bad += !sym_ok || !retarget_ok || !has_a || !rel_ok;
    } else {
      bad += 1;
    }
  }

  // sandbox_check with no operation asks whether a process is sandboxed. This program has
  // no profile and launchd has none; nothing is denied (profiles are not evaluated). Once
  // it applies a profile to itself it is sandboxed, and still nothing is denied.
  int self_boxed = sandbox_check(getpid(), NULL, 0);
  int init_boxed = sandbox_check(1, NULL, 0);
  int denied = sandbox_check(getpid(), "mach-lookup", 2 /*SANDBOX_FILTER_GLOBAL_NAME*/, "com.apple.cfprefsd.daemon");
  char* err = NULL;
  int applied = sandbox_init_with_parameters("temporary-sandbox", 2 /*SANDBOX_NAMED_BUILTIN*/, NULL, &err);
  int now_boxed = sandbox_check(getpid(), NULL, 0);
  int now_denied = sandbox_check(getpid(), "mach-lookup", 2, "com.apple.cfprefsd.daemon");
  printf("sandbox_check: sandboxed %d, launchd %d, denied %d; profile applied %d (%s): sandboxed %d, denied %d\n",
         self_boxed, init_boxed, denied, applied, err ? err : "", now_boxed, now_denied);
  bad += self_boxed != 0 || init_boxed != 0 || denied != 0 || applied != 0 || now_boxed != 1 || now_denied != 0;

  // An uncontainerized root caller is not subject to the app sandbox policy: the same
  // /Applications probe that is denied for a containerized non-root app must succeed here.
  uint64_t sb_result = 0xdeadbeefULL;
  int sb_root = raw_sandbox_check("file-test-existence", "/etc/passwd", &sb_result);
  int sb_root_errno = errno;
  int sb_wrapper = sandbox_check(getpid(), "file-test-existence", 1, "/etc/passwd");
  printf("raw file-test-existence (root, /etc/passwd): ret %d errno %d result %#llx; wrapper %d\n",
         sb_root, sb_root_errno, (unsigned long long)sb_result, sb_wrapper);
  bad += sb_root != 0 || sb_root_errno != 0 || sb_result != 0 || sb_wrapper != 0;

  sb_result = 0xdeadbeefULL;
  int sb_apps = raw_sandbox_check("file-test-existence", "/Applications/Cydia.app/Cydia", &sb_result);
  int sb_apps_errno = errno;
  int sb_apps_wrapper =
      sandbox_check(getpid(), "file-test-existence", 1, "/Applications/Cydia.app/Cydia");
  printf("raw file-test-existence (root, /Applications): ret %d errno %d result %#llx; wrapper %d\n",
         sb_apps, sb_apps_errno, (unsigned long long)sb_result, sb_apps_wrapper);
  bad += sb_apps != 0 || sb_apps_errno != 0 || sb_result != 0 || sb_apps_wrapper != 0;

  printf(bad ? "FAILED\n" : "done\n");
  return 0;
}
