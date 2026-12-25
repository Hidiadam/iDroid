// SPDX-License-Identifier: GPL-3.0-or-later

#include "sandbox.h"

#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <mutex>
#include <new>

#include "darwin.h"
#include "log.h"
#include "path.h"
#include "proc.h"
#include "shm.h"
#include "trap.h"

namespace idroid::sandbox {
namespace {

namespace d = idroid::darwin;

struct SharedKey {
  uint8_t key[kKeyLen];
  bool ready;
};

SharedKey* g_shared = nullptr;

// Per-process consumed sandbox extensions and cached executable privilege bits.
// Protected by g_ext_mu (locked across fork_guest() via before_fork/after_fork).
std::mutex g_ext_mu;
ExtensionTable g_exts;
// What the executable's temporary-exception path entitlements give it (PolicyContext::grants):
// kept apart from g_exts, so sandbox_extension_release cannot take them away. Cleared at exec.
ExtensionTable g_grants;
bool g_bypass_entitlement = false;
bool g_container_manager_entitlement = false;
char g_exe_path[path::kMax] = {};

bool fill_random_key(uint8_t out[kKeyLen]) {
  size_t got = 0;
  while (got < kKeyLen) {
    ssize_t n = getrandom(out + got, kKeyLen - got, 0);
    if (n > 0) {
      got += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    break;
  }
  if (got == kKeyLen) return true;
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  while (got < kKeyLen) {
    ssize_t n = read(fd, out + got, kKeyLen - got);
    if (n > 0) {
      got += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    close(fd);
    return false;
  }
  close(fd);
  return true;
}

const char* guest_path_from_host(const char* host_path) {
  if (!host_path || !host_path[0]) return nullptr;
  const size_t rlen = path::root_len() > 1 ? path::root_len() : 0;
  if (rlen > 0 && strncmp(host_path, path::root(), rlen) != 0) return nullptr;
  const char* g = host_path + rlen;
  if (g[0] == '/') return g;
  if (g[0] == '\0') return "/";
  return nullptr;
}

bool resolve_subject_canonical(const char* subj, char* out, size_t cap) {
  if (!subj || subj[0] != '/') return false;
  char hp[path::kMax], canon[path::kMax];
  if (path::resolve(subj, true, hp, canon) == 0 && canon[0] == '/') {
    return normalize_guest_path(canon, out, cap);
  }
  return normalize_guest_path(subj, out, cap);
}

bool current_self_container(char* out, size_t cap) {
  return proc::self_container(out, cap);
}

bool evaluate_guest_path_denied(const char* guest_path, bool need_write,
                                bool test_existence = false) {
  if (should_deny_macos_sip_write(d::g_macos_ssv, guest_path, need_write)) return true;
  if (!g_shared || !g_shared->ready) return false;
  const uint32_t euid = proc::cred().euid;
  if (euid == 0 || g_bypass_entitlement) return false;
  if (!is_potentially_protected_path(guest_path, test_existence)) return false;
  if (!proc::has_container()) return false;

  char self_container[kMaxPathLen];
  if (!current_self_container(self_container, sizeof self_container)) return false;

  char norm[kMaxSubjectLen];
  if (!target_requires_extension(self_container, guest_path, norm, sizeof norm, test_existence))
    return false;

  std::lock_guard<std::mutex> lock(g_ext_mu);
  if (g_exts.allows(norm, need_write)) return false;
  return !exception_grants_allow(&g_grants, norm, need_write);
}

void load_exception_grants(const char* exe, const char* key, Access access) {
  char paths[2048];
  const int n = trap::entitlement_strings(exe, key, paths, sizeof paths);
  std::lock_guard<std::mutex> lock(g_ext_mu);
  const char* p = paths;
  for (int i = 0; i < n; ++i, p += strlen(p) + 1) {
    if (p[0] == '/') g_grants.add(access, p);
  }
}

}  // namespace

void init() {
  g_shared = shm::make<SharedKey>();
  if (!fill_random_key(g_shared->key)) fatal("sandbox: cannot generate per-boot HMAC key");
  g_shared->ready = true;
}

void before_fork() { g_ext_mu.lock(); }

void after_fork(bool is_child) {
  if (is_child) new (&g_ext_mu) std::mutex();
  else g_ext_mu.unlock();
}

void on_exec(const char* canonical_exe_path) {
  {
    std::lock_guard<std::mutex> lock(g_ext_mu);
    g_exts.clear();
    g_grants.clear();
  }
  g_bypass_entitlement = false;
  g_container_manager_entitlement = false;
  g_exe_path[0] = '\0';
  if (!canonical_exe_path || !canonical_exe_path[0]) {
    proc::set_sandbox_bypass(false);
    return;
  }

  snprintf(g_exe_path, sizeof g_exe_path, "%s", canonical_exe_path);
  load_exception_grants(canonical_exe_path, "com.apple.security.temporary-exception.files.absolute-path.read-only",
                        Access::kReadOnly);
  load_exception_grants(canonical_exe_path, "com.apple.security.temporary-exception.files.absolute-path.read-write",
                        Access::kReadWrite);
  char val[16];
  if (trap::entitlement(canonical_exe_path, "com.apple.private.security.container-manager", val,
                        sizeof val) ||
      trap::entitlement(canonical_exe_path, "com.apple.private.sandbox.container-manager", val,
                        sizeof val)) {
    g_container_manager_entitlement = true;
    g_bypass_entitlement = true;
  }
  if (!g_bypass_entitlement &&
      (trap::entitlement(canonical_exe_path, "com.apple.private.security.no-sandbox", val,
                         sizeof val) ||
       trap::entitlement(canonical_exe_path, "com.apple.private.security.storage.AppDataContainers",
                         val, sizeof val))) {
    g_bypass_entitlement = true;
  }
  proc::set_sandbox_bypass(g_bypass_entitlement);
}

bool profile_vault_denied(const char* host_path, int fd) {
  // Profiles are not evaluated, but the vault that caches compiled ones is one no profile opens
  // to its own process: WFSandboxEnter (siriactionsd, BackgroundShortcutRunner) fills it before
  // applying the profile, then lists it and exits unless refused (NSFileReadNoPermissionError),
  // even as root. Other vaults stay open to their entitled, sandboxed owners (ThumbnailsAgent's
  // com.apple.QuickLook.thumbnailcache). The storage class test is #4020's.
  return proc::sandboxed(proc::self_pid()) && profile_vault(host_path, fd);
}


bool host_path_denied(const char* host_path, bool need_write) {
  const char* guest = guest_path_from_host(host_path);
  if (!guest) return false;
  if (should_deny_macos_sip_write(d::g_macos_ssv, guest, need_write)) return true;
  if (!g_shared || !g_shared->ready) return false;
  return evaluate_guest_path_denied(guest, need_write);
}

bool guest_path_denied(const char* guest_path, bool need_write) {
  if (!guest_path || guest_path[0] != '/') return false;
  if (should_deny_macos_sip_write(d::g_macos_ssv, guest_path, need_write)) return true;
  if (!g_shared || !g_shared->ready) return false;
  return evaluate_guest_path_denied(guest_path, need_write);
}

bool fd_denied(int fd, bool need_write) {
  if (!d::g_macos_ssv || !need_write || fd < 0) return false;
  char proc[32], buf[path::kMax];
  path::format_proc_self_fd(proc, sizeof proc, fd);
  ssize_t n = readlink(proc, buf, sizeof buf - 1);
  if (n <= 0) return false;
  buf[n] = '\0';
  return host_path_denied(buf, true);
}

CheckResult check_path_for_pid(int32_t target_pid, const char* guest_path, bool need_write,
                               bool test_existence) {
  if (!guest_path || guest_path[0] != '/') return CheckResult::kAllow;
  // Sealed System paths are enforced as EROFS by is_read_only_host_path()/is_read_only_fd();
  // SIP-protected Data paths are enforced as EPERM by evaluate_guest_path_denied()/fd_denied().
  const bool macos_write_denied =
      should_deny_macos_sip_write(d::g_macos_ssv, guest_path, need_write) ||
      (d::g_macos_ssv && need_write && d::is_macos_sealed_guest_path(guest_path));
  if (target_pid == 0 || target_pid == proc::self_pid()) {
    if (macos_write_denied) return CheckResult::kDeny;
    if (!g_shared || !g_shared->ready) return CheckResult::kAllow;
    return evaluate_guest_path_denied(guest_path, need_write, test_existence)
               ? CheckResult::kDeny
               : CheckResult::kAllow;
  }
  proc::Cred cred{};
  if (!proc::cred_of_pid(target_pid, &cred)) return CheckResult::kNoSuchProcess;
  if (macos_write_denied) return CheckResult::kDeny;
  if (!g_shared || !g_shared->ready) return CheckResult::kAllow;
  if (cred.euid == 0) return CheckResult::kAllow;

  char target_container[kMaxPathLen];
  if (!proc::container_of_pid(target_pid, target_container, sizeof target_container)) {
    return CheckResult::kAllow;
  }

  char norm[kMaxSubjectLen];
  if (!target_requires_extension(target_container, guest_path, norm, sizeof norm,
                                 test_existence)) {
    return CheckResult::kAllow;
  }

  // Use the running image's bypass decision published at exec (stable even if the binary on
  // disk is replaced while target_pid remains alive).
  if (proc::sandbox_bypass_of_pid(target_pid)) {
    return CheckResult::kAllow;
  }

  // Consumed sandbox extensions are process-local, so cross-process queries for a protected
  // path (another app's Data container or /private/var/{Keychains,keybags}) cannot determine
  // whether the target holds a matching extension; report ENOTSUP instead of unconditional allow.
  return CheckResult::kUnsupported;
}

bool caller_may_manage_containers() {
  char self_container[kMaxPathLen];
  current_self_container(self_container, sizeof self_container);
  return may_manage_containers(proc::cred().euid, g_container_manager_entitlement,
                               g_bypass_entitlement, self_container, g_exe_path);
}

int issue_extension(const char* ext_class, uint32_t type, const char* subject, uint64_t flags,
                    int32_t target_pid, char* out_tok, size_t out_cap) {
  if (!g_shared || !g_shared->ready) return d::ENOSYS_;
  if (!ext_class || !ext_class[0] || !subject) return d::EINVAL_;
  if (strlen(ext_class) >= kMaxClassLen || strlen(subject) >= kMaxSubjectLen) return d::EINVAL_;
  if (strchr(ext_class, ';') != nullptr) return d::EINVAL_;

  const char* token_subject = subject;
  char canon_subject[kMaxSubjectLen];
  const bool is_container = strcmp(ext_class, "com.apple.sandbox.container") == 0;
  if (is_container) {
    if (!caller_may_manage_containers()) return d::EPERM_;
  } else {
    Access mode = classify_extension(ext_class, type, subject);
    if (mode != Access::kNone) {
      if (!resolve_subject_canonical(subject, canon_subject, sizeof canon_subject)) return d::EINVAL_;
      if (evaluate_guest_path_denied(canon_subject, mode == Access::kReadWrite)) return d::EPERM_;
      // Authenticate the canonical file subject established at issuance so later symlink/alias
      // mutations between issue and consume cannot redirect or invalidate the grant.
      token_subject = canon_subject;
    }
  }

  TokenFields f{};
  f.target_pid = target_pid;
  f.type = type;
  f.flags = flags;
  snprintf(f.ext_class, sizeof f.ext_class, "%s", ext_class);
  snprintf(f.subject, sizeof f.subject, "%s", token_subject);
  if (!issue_token(g_shared->key, f, out_tok, out_cap)) return d::EINVAL_;
  return 0;
}

int consume_extension(const char* tok, size_t tok_len, int64_t* handle_out,
                      char* container_out, size_t container_cap) {
  if (!g_shared || !g_shared->ready) return d::ENOSYS_;
  if (container_out && container_cap > 0) container_out[0] = '\0';
  TokenFields f{};
  if (!verify_token(g_shared->key, tok, tok_len, proc::self_pid(), &f)) return d::EINVAL_;

  const bool is_container = strcmp(f.ext_class, "com.apple.sandbox.container") == 0;
  // A container's access is decided in assign_container, once the caller has its handle.
  Access mode = is_container ? Access::kNone : classify_extension(f.ext_class, f.type, f.subject);
  char canon[kMaxPathLen] = {};
  if (mode != Access::kNone) {
    // Use the already-canonicalized subject authenticated in the token without re-resolving
    // filesystem aliases at consume time.
    if (!normalize_guest_path(f.subject, canon, sizeof canon)) return d::EINVAL_;
  }

  int64_t handle = -1;
  {
    std::lock_guard<std::mutex> lock(g_ext_mu);
    handle = g_exts.add(mode, canon);
  }
  if (handle < 0) return d::ENOMEM_;

  if (is_container && container_out && container_cap > 0) {
    snprintf(container_out, container_cap, "%s", f.subject);
  }
  if (handle_out) *handle_out = handle;
  return 0;
}

int container_expected(uint64_t uargs) {
  uint64_t out[2];
  if (!trap::copy_in(out, uargs, sizeof out)) return d::EFAULT_;
  // The first answer is whether the caller was given a container. The second one's meaning is
  // not known; zero is what the caller finds when nothing is written.
  const uint64_t answer[2] = {proc::container_expected() ? 1u : 0u, 0};
  // Both or neither: the second target is tried with its own bytes before the first is written.
  uint64_t old;
  if (out[1] && (!trap::copy_in(&old, out[1], sizeof old) || !trap::copy_out(out[1], &old, sizeof old)))
    return d::EFAULT_;
  for (int i = 0; i < 2; ++i)
    if (out[i] && !trap::copy_out(out[i], &answer[i], sizeof answer[i])) return d::EFAULT_;
  return 0;
}

void assign_container(int64_t handle, const char* path) {
  if (proc::consume_container(path)) return;
  std::lock_guard<std::mutex> lock(g_ext_mu);
  g_exts.grant(handle, Access::kReadWrite, path);  // not if it was released meanwhile
}

int release_extension(int64_t handle) {
  if (handle <= 0) return d::EINVAL_;
  std::lock_guard<std::mutex> lock(g_ext_mu);
  return g_exts.release(handle) ? 0 : d::ENOENT_;
}

}  // namespace idroid::sandbox
