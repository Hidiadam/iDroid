// SPDX-License-Identifier: GPL-3.0-or-later

// The *at() calls with AT_SYMLINK_NOFOLLOW_ANY, as ditto and copyfile ask about each entry of
// a bundle: a final link is the link itself (as with AT_SYMLINK_NOFOLLOW), and a link before
// the last component is refused (ELOOP). fstatat, faccessat, fchmodat, fchownat, unlinkat
// and utimensat (which libc makes setattrlistat with FSOPT_NOFOLLOW_ANY) take the flag, and
// so does linkat, for both of its paths (its first is followed only with AT_SYMLINK_FOLLOW).
// A link's own owner is left out: ikernel shows a link a user made as root's (Linux keeps no
// user.* attribute on a link), so fchownat of a link itself is refused there.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "abi.h"

#ifndef AT_SYMLINK_NOFOLLOW_ANY
#define AT_SYMLINK_NOFOLLOW_ANY 0x0800
#endif

static int dir;

static const char* kind(const struct stat* st) {
  return S_ISLNK(st->st_mode) ? "link" : S_ISDIR(st->st_mode) ? "folder" : S_ISREG(st->st_mode) ? "file" : "other";
}

static void stat_at(const char* key, const char* name, int flags) {
  struct stat st;
  if (fstatat(dir, name, &st, flags)) REC(key, "errno %d", errno);
  else REC(key, "%s", kind(&st));
}

static void result(const char* key, int r) {
  REC(key, "%d", r ? errno : 0);
}

// The mode of the folder Current leads to, and whether a call changed it (then put back).
static const char* folder_mode(void) {
  struct stat st;
  if (fstatat(dir, "Versions/A", &st, 0)) return "gone";
  if ((st.st_mode & 07777) == 0755) return "unchanged";
  fchmodat(dir, "Versions/A", 0755, 0);
  return "changed";
}

// The mode of the file the links lead to, and whether a call changed it.
static const char* target_mode(void) {
  struct stat st;
  if (fstatat(dir, "Versions/A/Binary", &st, 0)) return "gone";
  return (st.st_mode & 07777) == 0644 ? "unchanged" : "changed";
}

int main(void) {
  char raw[] = "/tmp/abi-atnofollowany-XXXXXX";
  if (!mkdtemp(raw)) return 1;
  char top[PATH_MAX];
  if (!realpath(raw, top)) return 1;
  dir = open(top, O_RDONLY | O_DIRECTORY);
  if (dir < 0) return 1;
  // A framework's layout: Versions/Current is a link to A, the top-level Binary a link
  // through it, and Current a link to a folder.
  if (mkdirat(dir, "Versions", 0755) || mkdirat(dir, "Versions/A", 0755)) return 1;
  int f = openat(dir, "Versions/A/Binary", O_CREAT | O_WRONLY, 0644);
  if (f < 0) return 1;
  close(f);
  if (fchmodat(dir, "Versions/A/Binary", 0644, 0)) return 1;
  if (symlinkat("A", dir, "Versions/Current") || symlinkat("Versions/Current/Binary", dir, "Binary") ||
      symlinkat("Versions/Current", dir, "Current"))
    return 1;

  stat_at("fstatat folder link, none", "Current", 0);
  stat_at("fstatat folder link, nofollow", "Current", AT_SYMLINK_NOFOLLOW);
  stat_at("fstatat folder link, nofollow any", "Current", AT_SYMLINK_NOFOLLOW_ANY);
  stat_at("fstatat file link, nofollow any", "Binary", AT_SYMLINK_NOFOLLOW_ANY);
  stat_at("fstatat file, nofollow any", "Versions/A/Binary", AT_SYMLINK_NOFOLLOW_ANY);
  stat_at("fstatat through a link, nofollow", "Versions/Current/Binary", AT_SYMLINK_NOFOLLOW);
  stat_at("fstatat through a link, nofollow any", "Versions/Current/Binary", AT_SYMLINK_NOFOLLOW_ANY);

  result("faccessat file link, nofollow any", faccessat(dir, "Binary", F_OK, AT_SYMLINK_NOFOLLOW_ANY));
  result("faccessat file, nofollow any", faccessat(dir, "Versions/A/Binary", R_OK, AT_SYMLINK_NOFOLLOW_ANY));
  result("faccessat through a link, nofollow any",
         faccessat(dir, "Versions/Current/Binary", F_OK, AT_SYMLINK_NOFOLLOW_ANY));

  result("fchmodat file link, nofollow any", fchmodat(dir, "Binary", 0600, AT_SYMLINK_NOFOLLOW_ANY));
  REC("fchmodat file link, target", "%s", target_mode());
  result("fchmodat file, nofollow any", fchmodat(dir, "Versions/A/Binary", 0644, AT_SYMLINK_NOFOLLOW_ANY));
  result("fchmodat through a link, nofollow any",
         fchmodat(dir, "Versions/Current/Binary", 0600, AT_SYMLINK_NOFOLLOW_ANY));
  REC("fchmodat through a link, target", "%s", target_mode());

  result("fchownat file, nofollow any",
         fchownat(dir, "Versions/A/Binary", getuid(), getgid(), AT_SYMLINK_NOFOLLOW_ANY));
  result("fchownat through a link, nofollow any",
         fchownat(dir, "Versions/Current/Binary", getuid(), getgid(), AT_SYMLINK_NOFOLLOW_ANY));

  // A name ending in a slash asks for the folder a last link names: it is followed whatever
  // AT_SYMLINK_NOFOLLOW says, and with AT_SYMLINK_NOFOLLOW_ANY that is a link to refuse.
  stat_at("fstatat folder link/, nofollow", "Current/", AT_SYMLINK_NOFOLLOW);
  stat_at("fstatat folder link/, nofollow any", "Current/", AT_SYMLINK_NOFOLLOW_ANY);
  result("faccessat folder link/, nofollow", faccessat(dir, "Current/", F_OK, AT_SYMLINK_NOFOLLOW));
  result("faccessat folder link/, nofollow any", faccessat(dir, "Current/", F_OK, AT_SYMLINK_NOFOLLOW_ANY));
  result("fchmodat folder link/, nofollow", fchmodat(dir, "Current/", 0700, AT_SYMLINK_NOFOLLOW));
  REC("fchmodat folder link/, nofollow, folder", "%s", folder_mode());
  result("fchmodat folder link/, nofollow any", fchmodat(dir, "Current/", 0700, AT_SYMLINK_NOFOLLOW_ANY));
  REC("fchmodat folder link/, nofollow any, folder", "%s", folder_mode());
  result("fchownat folder link/, nofollow", fchownat(dir, "Current/", getuid(), getgid(), AT_SYMLINK_NOFOLLOW));
  result("fchownat folder link/, nofollow any",
         fchownat(dir, "Current/", getuid(), getgid(), AT_SYMLINK_NOFOLLOW_ANY));

  const struct timespec times[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
  result("utimensat file, nofollow any", utimensat(dir, "Versions/A/Binary", times, AT_SYMLINK_NOFOLLOW_ANY));
  result("utimensat through a link, nofollow any",
         utimensat(dir, "Versions/Current/Binary", times, AT_SYMLINK_NOFOLLOW_ANY));

  result("linkat file, nofollow any", linkat(dir, "Versions/A/Binary", dir, "Hard", AT_SYMLINK_NOFOLLOW_ANY));
  result("linkat file link, none", linkat(dir, "Binary", dir, "Hard4", 0));
  stat_at("linkat file link, none, made", "Hard4", AT_SYMLINK_NOFOLLOW);
  result("linkat file link, nofollow any", linkat(dir, "Binary", dir, "Hard5", AT_SYMLINK_NOFOLLOW_ANY));
  stat_at("linkat file link, nofollow any, made", "Hard5", AT_SYMLINK_NOFOLLOW);
  result("linkat file link, follow and nofollow any",
         linkat(dir, "Binary", dir, "Hard6", AT_SYMLINK_FOLLOW | AT_SYMLINK_NOFOLLOW_ANY));
  result("linkat through a link, nofollow any",
         linkat(dir, "Versions/Current/Binary", dir, "Hard2", AT_SYMLINK_NOFOLLOW_ANY));
  result("linkat into a link, nofollow any",
         linkat(dir, "Versions/A/Binary", dir, "Current/Hard3", AT_SYMLINK_NOFOLLOW_ANY));

  result("unlinkat through a link, nofollow any", unlinkat(dir, "Versions/Current/Binary", AT_SYMLINK_NOFOLLOW_ANY));
  REC("unlinkat through a link, target", "%s", target_mode());
  result("unlinkat file link, nofollow any", unlinkat(dir, "Binary", AT_SYMLINK_NOFOLLOW_ANY));
  stat_at("unlinkat file link, the link", "Binary", AT_SYMLINK_NOFOLLOW);
  REC("unlinkat file link, target", "%s", target_mode());

  unlinkat(dir, "Hard", 0);
  unlinkat(dir, "Hard2", 0);
  unlinkat(dir, "Hard4", 0);
  unlinkat(dir, "Hard5", 0);
  unlinkat(dir, "Hard6", 0);
  unlinkat(dir, "Versions/A/Hard3", 0);
  unlinkat(dir, "Binary", 0);
  unlinkat(dir, "Current", 0);
  unlinkat(dir, "Versions/Current", 0);
  unlinkat(dir, "Versions/A/Binary", 0);
  unlinkat(dir, "Versions/A", AT_REMOVEDIR);
  unlinkat(dir, "Versions", AT_REMOVEDIR);
  close(dir);
  rmdir(top);
  ABI_END();
  return 0;
}
