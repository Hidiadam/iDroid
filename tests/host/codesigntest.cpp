// SPDX-License-Identifier: GPL-3.0-or-later

// Host unit tests for kernel/codesign_parse.h: validates thin and fat arm64e
// Mach-O signature parsing, bounded string extraction, malformed SuperBlob/load-command
// bounds, and duplicate-slot ownership cleanup.
//   scripts/test-host.sh
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../kernel/codesign_der.h"
#include "../../kernel/codesign_parse.h"

namespace cp = idroid::trap::codesign_parse;

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

static void put_be32(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
  buf[off + 0] = static_cast<uint8_t>(v >> 24);
  buf[off + 1] = static_cast<uint8_t>(v >> 16);
  buf[off + 2] = static_cast<uint8_t>(v >> 8);
  buf[off + 3] = static_cast<uint8_t>(v);
}

static void put_le32(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
  memcpy(buf.data() + off, &v, 4);
}

static int make_memfd(const std::vector<uint8_t>& bytes) {
  int fd = static_cast<int>(syscall(SYS_memfd_create, "codesigntest", 1 /* MFD_CLOEXEC */));
  if (fd < 0) return -1;
  size_t off = 0;
  while (off < bytes.size()) {
    ssize_t w = write(fd, bytes.data() + off, bytes.size() - off);
    if (w <= 0) {
      close(fd);
      return -1;
    }
    off += static_cast<size_t>(w);
  }
  return fd;
}

static std::vector<uint8_t> build_codedir(uint32_t version, uint8_t hash_type, const char* ident,
                                          bool nul_ident, const char* team, bool nul_team,
                                          uint32_t cd_flags = 0) {
  const size_t ilen = ident ? strlen(ident) + (nul_ident ? 1 : 0) : 0;
  const size_t tlen = team ? strlen(team) + (nul_team ? 1 : 0) : 0;
  const size_t hdr = 56;
  std::vector<uint8_t> cd(hdr + ilen + tlen, 0);
  put_be32(cd, 0, 0xfade0c02);
  put_be32(cd, 4, static_cast<uint32_t>(cd.size()));
  put_be32(cd, 8, version);
  put_be32(cd, 12, cd_flags);
  cd[37] = hash_type;
  uint32_t cursor = hdr;
  if (ident) {
    put_be32(cd, 20, cursor);
    memcpy(cd.data() + cursor, ident, strlen(ident));
    cursor += static_cast<uint32_t>(ilen);
  }
  if (team && version >= 0x20200) {
    put_be32(cd, 48, cursor);
    memcpy(cd.data() + cursor, team, strlen(team));
  }
  return cd;
}

static std::vector<uint8_t> build_blob(uint32_t magic, const char* payload, size_t plen) {
  std::vector<uint8_t> b(8 + plen, 0);
  put_be32(b, 0, magic);
  put_be32(b, 4, static_cast<uint32_t>(b.size()));
  if (plen) memcpy(b.data() + 8, payload, plen);
  return b;
}

struct SuperSlot {
  uint32_t type;
  std::vector<uint8_t> data;
};

static std::vector<uint8_t> build_superblob(const std::vector<SuperSlot>& slots,
                                            uint32_t override_count = 0,
                                            uint32_t extra_trailing = 0) {
  const size_t idx_size = 12 + slots.size() * 8;
  size_t total = idx_size;
  for (const auto& sl : slots) total += sl.data.size();
  std::vector<uint8_t> sb(total + extra_trailing, 0);
  put_be32(sb, 0, 0xfade0cc0);
  put_be32(sb, 4, static_cast<uint32_t>(total));
  put_be32(sb, 8, override_count ? override_count : static_cast<uint32_t>(slots.size()));
  size_t off = idx_size;
  for (size_t i = 0; i < slots.size(); ++i) {
    put_be32(sb, 12 + i * 8, slots[i].type);
    put_be32(sb, 12 + i * 8 + 4, static_cast<uint32_t>(off));
    memcpy(sb.data() + off, slots[i].data.data(), slots[i].data.size());
    off += slots[i].data.size();
  }
  return sb;
}

static std::vector<uint8_t> build_thin_macho(const std::vector<uint8_t>& superblob,
                                             uint32_t cmd_csz = 16) {
  const size_t cmds_off = 32;
  const size_t sig_off = 256;
  std::vector<uint8_t> img(sig_off + superblob.size(), 0);
  put_le32(img, 0, 0xFEEDFACF);
  put_le32(img, 16, 1);
  put_le32(img, 20, 16);
  put_le32(img, cmds_off + 0, 0x1d);
  put_le32(img, cmds_off + 4, cmd_csz);
  put_le32(img, cmds_off + 8, static_cast<uint32_t>(sig_off));
  put_le32(img, cmds_off + 12, static_cast<uint32_t>(superblob.size()));
  memcpy(img.data() + sig_off, superblob.data(), superblob.size());
  return img;
}

int main() {
  // 1. Valid thin Mach-O with SHA-256 CodeDirectory, XML ents, DER ents.
  {
    auto cd = build_codedir(0x20400, 2, "com.example.test", true, "TEAMID1234", true);
    const char* xml = "<plist><dict><key>get-task-allow</key><true/></dict></plist>";
    const char* der = "DERDATA";
    auto sb = build_superblob({
        {0, cd},
        {5, build_blob(0xfade7171, xml, strlen(xml))},
        {7, build_blob(0xfade7172, der, strlen(der))},
    });
    auto img = build_thin_macho(sb);
    int fd = make_memfd(img);
    check(fd >= 0, "create thin memfd");
    cp::ParsedSig sig{};
    check(cp::parse_macho_signature(fd, &sig), "valid thin signature parses");
    close(fd);
    uint8_t want_sha[32];
    cp::sha256(cd.data(), cd.size(), want_sha);
    check(strcmp(sig.ident, "com.example.test") == 0, "thin ident matches");
    check(strcmp(sig.team, "TEAMID1234") == 0, "thin team matches");
    check(sig.has_cdhash && memcmp(sig.cdhash, want_sha, 20) == 0, "thin cdhash matches SHA-256");
    check(sig.superblob_len == sb.size() && sig.ents_len == 8 + strlen(xml) &&
              sig.der_len == 8 + strlen(der),
          "thin superblob/ents/der lengths match");
    cp::free_parsed_sig(&sig);
  }

  // 2. Fat Mach-O selecting arm64e slice.
  {
    auto cd = build_codedir(0x20400, 2, "com.example.fat", true, "FATTEAM99", true);
    auto sb = build_superblob({{0, cd}});
    auto slice = build_thin_macho(sb);
    const size_t slice1_off = 0x2000;
    const size_t slice2_off = 0x4000;
    std::vector<uint8_t> fat(slice2_off + slice.size(), 0);
    put_be32(fat, 0, 0xCAFEBABE);
    put_be32(fat, 4, 2);
    // Arch 0: arm64 (subtype 0)
    put_be32(fat, 8 + 0, 0x0100000C);
    put_be32(fat, 8 + 4, 0);
    put_be32(fat, 8 + 8, static_cast<uint32_t>(slice1_off));
    // Arch 1: arm64e (subtype 2)
    put_be32(fat, 28 + 0, 0x0100000C);
    put_be32(fat, 28 + 4, 0x80000002u);
    put_be32(fat, 28 + 8, static_cast<uint32_t>(slice2_off));
    memcpy(fat.data() + slice2_off, slice.data(), slice.size());
    int fd = make_memfd(fat);
    cp::ParsedSig sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig), "fat Mach-O arm64e slice parses");
    if (fd >= 0) close(fd);
    check(sig.slice_offset == slice2_off && strcmp(sig.ident, "com.example.fat") == 0 &&
              strcmp(sig.team, "FATTEAM99") == 0,
          "fat Mach-O selected arm64e slice");
    cp::free_parsed_sig(&sig);
  }

  // 3. SuperBlob huge count + wraparound offsets/lengths do not crash or read OOB.
  {
    std::vector<uint8_t> bad_slot1(8, 0);
    put_be32(bad_slot1, 0, 0xfade7171);
    put_be32(bad_slot1, 4, 0xFFFFFFFCu);  // uint32 overflow trap in old boff + blen
    auto sb = build_superblob({{5, bad_slot1}}, 0x100000u);
    // Corrupt slot 0 offset to 0xFFFFFFFC and keep another bad blob.
    std::vector<uint8_t> raw_sb(64, 0);
    put_be32(raw_sb, 0, 0xfade0cc0);
    put_be32(raw_sb, 4, 64);
    put_be32(raw_sb, 8, 0x100000u);
    put_be32(raw_sb, 12, 0);
    put_be32(raw_sb, 16, 0xFFFFFFFCu);
    put_be32(raw_sb, 20, 5);
    put_be32(raw_sb, 24, 32);
    put_be32(raw_sb, 32, 0xfade7171);
    put_be32(raw_sb, 36, 0xFFFFFFFCu);
    auto img = build_thin_macho(raw_sb);
    int fd = make_memfd(img);
    cp::ParsedSig sig{};
    check(fd >= 0 && !cp::parse_macho_signature(fd, &sig),
          "huge count + uint32 wraparound safely rejected without OOB");
    if (fd >= 0) close(fd);
    check(sig.ents == nullptr && !sig.has_cdhash, "malformed slots produced no allocations");
    cp::free_parsed_sig(&sig);
    (void)sb;
  }

  // 4. Truncated CodeDirectory (blen = 12) + unterminated ident/team bounded to blob end.
  {
    std::vector<uint8_t> tiny_cd(12, 0);
    put_be32(tiny_cd, 0, 0xfade0c02);
    put_be32(tiny_cd, 4, 12);
    put_be32(tiny_cd, 8, 0x20400);
    auto sb_tiny = build_superblob({{0, tiny_cd}});
    int fd = make_memfd(build_thin_macho(sb_tiny));
    cp::ParsedSig sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig),
          "truncated CodeDirectory handled safely");
    if (fd >= 0) close(fd);
    check(sig.ident[0] == '\0' && sig.team[0] == '\0', "truncated CodeDirectory leaves strings empty");
    cp::free_parsed_sig(&sig);

    auto unterminated = build_codedir(0x20400, 2, "AB", false, "XY", false);
    // Keep last two bytes non-NUL right at blob boundary; trailing padding differs from cd size.
    std::vector<uint8_t> guard_tail(16, 'Z');
    auto sb_unterm = build_superblob({{0, unterminated}}, 0, static_cast<uint32_t>(guard_tail.size()));
    memcpy(sb_unterm.data() + sb_unterm.size() - guard_tail.size(), guard_tail.data(),
           guard_tail.size());
    fd = make_memfd(build_thin_macho(sb_unterm));
    cp::ParsedSig sig2{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig2),
          "unterminated ident/team within blob parses");
    if (fd >= 0) close(fd);
    check(strcmp(sig2.ident, "ABXY") == 0 && strcmp(sig2.team, "XY") == 0,
          "unterminated ident/team terminated cleanly at blob boundary without reading trailing Zs");
    check(strchr(sig2.team, 'Z') == nullptr && strchr(sig2.ident, 'Z') == nullptr,
          "bounded copy stops strictly at blen");
    cp::free_parsed_sig(&sig2);
  }

  // 5. Load command infinite-spin guard (csz == 0), truncated cmd (csz == 12), and duplicate slots.
  {
    auto img0 = build_thin_macho(build_superblob({{5, build_blob(0xfade7171, "A", 1)}}), 0);
    int fd = make_memfd(img0);
    cp::ParsedSig sig0{};
    check(fd >= 0 && !cp::parse_macho_signature(fd, &sig0) && sig0.ents == nullptr &&
              sig0.superblob == nullptr,
          "csz=0 exits cleanly without parsing signature or spinning");
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&sig0);

    auto img_short = build_thin_macho(build_superblob({{5, build_blob(0xfade7171, "A", 1)}}), 12);
    fd = make_memfd(img_short);
    cp::ParsedSig sig_short{};
    check(fd >= 0 && !cp::parse_macho_signature(fd, &sig_short) && sig_short.ents == nullptr,
          "truncated LC_CODE_SIGNATURE (csz=12) safely skipped");
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&sig_short);

    auto cd = build_codedir(0x20400, 2, "dup.id", true, nullptr, false);
    auto sb_dup = build_superblob({
        {0, cd},
        {5, build_blob(0xfade7171, "FIRST", 5)},
        {5, build_blob(0xfade7171, "SECOND", 6)},
        {7, build_blob(0xfade7172, "D1", 2)},
        {7, build_blob(0xfade7172, "D22", 3)},
    });
    fd = make_memfd(build_thin_macho(sb_dup));
    cp::ParsedSig sig_dup{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig_dup), "duplicate slots parse");
    if (fd >= 0) close(fd);
    check(sig_dup.ents_len == 14 && memcmp(sig_dup.ents + 8, "SECOND", 6) == 0 &&
              sig_dup.der_len == 11 && memcmp(sig_dup.der + 8, "D22", 3) == 0,
          "duplicate slots replace cleanly without leak");
    cp::free_parsed_sig(&sig_dup);
  }

  // 6. Lazy CDHash defers SHA-256 until ensure_cdhash() and matches eager result.
  {
    auto cd_sha1 = build_codedir(0x20400, 1, "com.example.lazy", true, "LAZYTEAM", true);
    auto cd_sha256 = build_codedir(0x20400, 2, "com.example.lazy", true, "LAZYTEAM", true);
    auto sb = build_superblob({{0, cd_sha1}, {0x1000, cd_sha256}});
    int fd = make_memfd(build_thin_macho(sb));
    cp::ParsedSig sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig, /*eager_cdhash=*/false),
          "lazy parse succeeds");
    if (fd >= 0) close(fd);
    check(strcmp(sig.ident, "com.example.lazy") == 0 && strcmp(sig.team, "LAZYTEAM") == 0,
          "lazy parse extracts ident and team without hashing");
    check(!sig.has_cdhash && sig.cd_pending, "lazy parse defers cdhash computation");
    uint8_t want_sha[32];
    cp::sha256(cd_sha256.data(), cd_sha256.size(), want_sha);
    check(cp::ensure_cdhash(&sig) && sig.has_cdhash && !sig.cd_pending &&
              memcmp(sig.cdhash, want_sha, 20) == 0,
          "ensure_cdhash computes matching alternate SHA-256 CodeDirectory digest");
    check(cp::ensure_cdhash(&sig) && memcmp(sig.cdhash, want_sha, 20) == 0,
          "ensure_cdhash is idempotent on repeat calls");
    cp::free_parsed_sig(&sig);

    // SHA-1-only CodeDirectory has no SHA-256 CDHash.
    auto sb_sha1 = build_superblob({{0, cd_sha1}});
    fd = make_memfd(build_thin_macho(sb_sha1));
    cp::ParsedSig sig_no_sha256{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig_no_sha256, /*eager_cdhash=*/false),
          "SHA-1-only lazy parse succeeds");
    if (fd >= 0) close(fd);
    check(!sig_no_sha256.has_cdhash && !sig_no_sha256.cd_pending &&
              !cp::ensure_cdhash(&sig_no_sha256),
          "ensure_cdhash returns false when no SHA-256 CodeDirectory exists");
    cp::free_parsed_sig(&sig_no_sha256);
  }

  // 7. On-demand superblob and CDHash when keep_superblob=false (no superblob retained in RAM).
  {
    auto cd = build_codedir(0x20400, 2, "com.example.ondemand", true, "ONDEMAND1", true);
    const char* xml = "<plist><dict><key>k</key><true/></dict></plist>";
    auto sb = build_superblob({
        {0, cd},
        {5, build_blob(0xfade7171, xml, strlen(xml))},
    });
    int fd = make_memfd(build_thin_macho(sb));
    cp::ParsedSig sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig, /*eager_cdhash=*/false,
                                               /*keep_superblob=*/false),
          "keep_superblob=false parse succeeds");
    check(sig.superblob == nullptr && sig.superblob_len == sb.size(),
          "keep_superblob=false retains length/offset without allocating superblob");
    check(strcmp(sig.ident, "com.example.ondemand") == 0 && strcmp(sig.team, "ONDEMAND1") == 0 &&
              sig.ents_len == 8 + strlen(xml),
          "keep_superblob=false keeps ident, team, and entitlements");
    check(!sig.has_cdhash && sig.cd_pending &&
              cp::ensure_cdhash_status(&sig, -1) == cp::CdhashResult::kIoError &&
              !sig.has_cdhash && sig.cd_pending,
          "ensure_cdhash_status reports kIoError on missing fd and preserves cd_pending");
    int empty_fd = make_memfd({});
    check(empty_fd >= 0 &&
              cp::ensure_cdhash_status(&sig, empty_fd) == cp::CdhashResult::kIoError &&
              !sig.has_cdhash && sig.cd_pending,
          "ensure_cdhash_status reports kIoError on truncated fd and preserves cd_pending");
    uint8_t* fail_sb = nullptr;
    int io_err = 0;
    check(!cp::read_superblob(empty_fd, sig, &fail_sb, &io_err) && fail_sb == nullptr && io_err == EIO,
          "read_superblob reports EIO on truncated fd instead of ENOENT");
    if (empty_fd >= 0) close(empty_fd);
    uint8_t want_sha[32];
    cp::sha256(cd.data(), cd.size(), want_sha);
    check(cp::ensure_cdhash_status(&sig, fd) == cp::CdhashResult::kOk && sig.has_cdhash &&
              !sig.cd_pending && memcmp(sig.cdhash, want_sha, 20) == 0,
          "ensure_cdhash reads CodeDirectory from fd and matches SHA-256");
    uint8_t* raw_sb = nullptr;
    check(cp::read_superblob(fd, sig, &raw_sb, &io_err) && raw_sb != nullptr &&
              memcmp(raw_sb, sb.data(), sb.size()) == 0,
          "read_superblob reads exact embedded CS_SuperBlob on demand");
    free(raw_sb);
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&sig);

    // Confirm SHA-1-only image returns kAbsent (not kIoError) even when fd == -1.
    auto cd_sha1 = build_codedir(0x20400, 1, "com.example.sha1only", true, nullptr, false);
    auto sb_sha1 = build_superblob({{0, cd_sha1}});
    int fd1 = make_memfd(build_thin_macho(sb_sha1));
    cp::ParsedSig sig1{};
    check(fd1 >= 0 && cp::parse_macho_signature(fd1, &sig1, /*eager_cdhash=*/false,
                                                /*keep_superblob=*/false),
          "SHA-1-only keep_superblob=false parse succeeds");
    if (fd1 >= 0) close(fd1);
    check(cp::ensure_cdhash_status(&sig1, -1) == cp::CdhashResult::kAbsent,
          "ensure_cdhash_status distinguishes absent SHA-256 CodeDirectory from I/O error");
    cp::free_parsed_sig(&sig1);
  }

  // 7. Platform vs third-party binary classification (CS_OPS_STATUS & VALIDATION_CATEGORY).
  // Assert literal XNU osfmk/kern/cs_blobs.h ABI numbers independently of constants:
  //   CS_DYLD_PLATFORM = 0x02000000, CS_PLATFORM_BINARY = 0x04000000,
  //   VALIDATION_CATEGORY: PLATFORM = 1, DEVELOPMENT = 3, APP_STORE = 4.
  {
    check(cp::is_system_binary_path("/System/Applications/Calculator.app/Contents/MacOS/Calculator"),
          "System Applications is system path");
    check(cp::is_system_binary_path("/System/Cryptexes/App/System/Applications/Safari.app/Contents/MacOS/Safari"),
          "System Cryptexes Safari is system path");
    check(cp::is_system_binary_path("/usr/libexec/securityd"), "/usr/libexec is system path");
    check(cp::is_system_binary_path("/sbin/launchd") && cp::is_system_binary_path("/bin/sh"),
          "/sbin and /bin are system paths");
    check(!cp::is_system_binary_path("/System/Volumes/Data/Applications/ThirdParty.app/Contents/MacOS/App"),
          "/System/Volumes/Data is excluded from immutable system paths");
    check(!cp::is_system_binary_path("/usr/local/bin/tool"),
          "/usr/local is excluded from immutable system paths");
    check(!cp::is_system_binary_path("/private/var/containers/Bundle/Application/UUID/App.app/App"),
          "iOS app bundle directory is not a system path");
    check(!cp::is_system_binary_path("/Applications/ThirdParty.app/Contents/MacOS/App"),
          "macOS /Applications is not an immutable system path");

    // Migrated Apple system app (empty team ID) keeps platform binary flags & category (1).
    cp::ParsedSig apple_app{};
    snprintf(apple_app.ident, sizeof apple_app.ident, "com.apple.mobilesafari");
    const char* safari_ios = "/private/var/containers/Bundle/Application/UUID-APPLE/MobileSafari.app/MobileSafari";
    check(cp::is_platform_binary(safari_ios, apple_app),
          "migrated Apple system app with empty team stays platform binary");
    const uint32_t apple_flags = cp::status_flags_for(safari_ios, apple_app);
    check((apple_flags & 0x02000000u) != 0 && (apple_flags & 0x04000000u) != 0,
          "migrated Apple system app sets CS_DYLD_PLATFORM and CS_PLATFORM_BINARY");
    check(cp::validation_category_for(safari_ios, apple_app) == 1u,
          "migrated Apple system app reports XNU PLATFORM validation category (1)");

    // Non-ad-hoc signed third-party app (non-empty team -> approximated as App Store = 4).
    auto cd_store = build_codedir(0x20400, 2, "com.thirdparty.app", true, "AB12CD34EF", true, 0);
    int fd = make_memfd(build_thin_macho(build_superblob({{0, cd_store}})));
    cp::ParsedSig store_sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &store_sig), "third-party store signature parses");
    if (fd >= 0) close(fd);
    const char* app_ios = "/private/var/containers/Bundle/Application/UUID-3P/MyApp.app/MyApp";
    check(store_sig.cd_flags == 0 && !cp::is_platform_binary(app_ios, store_sig),
          "third-party iOS app with Team ID is not platform binary");
    const uint32_t store_flags = cp::status_flags_for(app_ios, store_sig);
    check((store_flags & cp::kCsBaseFlags) == cp::kCsBaseFlags &&
              (store_flags & 0x02000000u) != 0 &&
              (store_flags & 0x04000000u) == 0,
          "third-party iOS app keeps CS_DYLD_PLATFORM (platform dyld) and clears CS_PLATFORM_BINARY");
    check(cp::validation_category_for(app_ios, store_sig) == 4u,
          "third-party signed app reports XNU APP_STORE validation category (4)");
    check(!cp::is_platform_binary("/System/Volumes/Data/Applications/MyApp.app/Contents/MacOS/MyApp", store_sig),
          "third-party macOS app on Data volume is not platform binary");
    check(cp::is_platform_binary("/usr/libexec/helper", store_sig),
          "immutable /usr/libexec binary remains platform binary even if a team string is present");
    cp::free_parsed_sig(&store_sig);

    // A repackaged third-party app can have a CodeDirectory with no team offset.
    auto cd_no_team = build_codedir(0x20400, 2, "Repackaged", true, nullptr, false);
    fd = make_memfd(build_thin_macho(build_superblob({{0, cd_no_team}})));
    cp::ParsedSig no_team{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &no_team), "teamless app signature parses");
    if (fd >= 0) close(fd);
    for (const char* path : {app_ios, "/var/containers/Bundle/Application/UUID-3P/MyApp.app/MyApp"}) {
      check(cp::status_flags_for(path, no_team) == cp::kCsBaseFlags,
            "teamless third-party app clears CS_PLATFORM_BINARY");
      check(cp::validation_category_for(path, no_team) != cp::kValidationCategoryPlatform,
            "teamless third-party app has a non-platform validation category");
    }
    cp::free_parsed_sig(&no_team);

    // Sideloaded app signed by idroid-installd (team IDROIDAPPS + CS_ADHOC -> Development = 3).
    auto cd_side = build_codedir(0x20400, 2, "com.sideload.app", true, "IDROIDAPPS", true, cp::kCsAdhocFlag);
    fd = make_memfd(build_thin_macho(build_superblob({{0, cd_side}})));
    cp::ParsedSig side_sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &side_sig), "IDROIDAPPS sideload signature parses");
    if (fd >= 0) close(fd);
    check(side_sig.cd_flags == cp::kCsAdhocFlag && !cp::is_platform_binary(app_ios, side_sig),
          "IDROIDAPPS sideloaded app is not platform binary");
    const uint32_t side_flags = cp::status_flags_for(app_ios, side_sig);
    check((side_flags & 0x02000000u) != 0 &&
              (side_flags & 0x04000000u) == 0 &&
              (side_flags & cp::kCsAdhocFlag) == 0,
          "IDROIDAPPS app keeps CS_DYLD_PLATFORM and clears CS_PLATFORM_BINARY without CS_ADHOC");
    check(cp::validation_category_for(app_ios, side_sig) == 3u,
          "IDROIDAPPS app reports XNU DEVELOPMENT validation category (3)");
    cp::free_parsed_sig(&side_sig);
  }

  // 8. Direct parse_cdhash_at() matches parse_macho_signature() and rejects corrupt/short blobs.
  {
    auto cd = build_codedir(0x20400, 2, "cdhash.match", true, "TEAM123456", true);
    auto sb = build_superblob({{0, cd}});
    auto img = build_thin_macho(sb);
    int fd = make_memfd(img);
    cp::ParsedSig sig{};
    uint8_t fast_cdhash[20]{};
    const bool parsed_full = fd >= 0 && cp::parse_macho_signature(fd, &sig) && sig.has_cdhash;
    const bool parsed_fast = fd >= 0 && cp::parse_cdhash_at(fd, 256, static_cast<uint32_t>(sb.size()), fast_cdhash);
    check(parsed_full && parsed_fast && memcmp(sig.cdhash, fast_cdhash, 20) == 0,
          "parse_cdhash_at matches parse_macho_signature SHA-256 cdhash");
    check(!cp::parse_cdhash_at(fd, 256, 8, fast_cdhash), "parse_cdhash_at rejects short sig_size");
    check(!cp::parse_cdhash_at(fd, 0, 64, fast_cdhash), "parse_cdhash_at rejects non-superblob offset");
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&sig);
  }

  // 9. Entitlements as XML only get the DER form XNU answers CS_OPS_DER_ENTITLEMENTS_BLOB
  //    with; a signature with a DER blob keeps its own, and XML with no DER form gets none.
  {
    auto tlv = [](uint8_t tag, const std::vector<uint8_t>& content) {
      std::vector<uint8_t> out = {tag, static_cast<uint8_t>(content.size())};  // all under 128 bytes
      out.insert(out.end(), content.begin(), content.end());
      return out;
    };
    auto text = [&](const char* str) {
      return tlv(0x0c, std::vector<uint8_t>(str, str + strlen(str)));
    };
    auto entry = [&](const char* key, const std::vector<uint8_t>& value) {
      std::vector<uint8_t> pair = text(key);
      pair.insert(pair.end(), value.begin(), value.end());
      return tlv(0x30, pair);
    };
    auto join = [](std::initializer_list<std::vector<uint8_t>> parts) {
      std::vector<uint8_t> out;
      for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
      return out;
    };
    // Not in the keys' order, as a signer may write them.
    const char* xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "\t<key>com.apple.developer.icloud-services</key>\n"
        "\t<array>\n\t\t<string>CloudKit</string>\n\t</array>\n"
        "\t<key>application-identifier</key>\n\t<string>TEAMID1234.com.example.test</string>\n"
        "\t<key>get-task-allow</key>\n\t<true/>\n"
        "\t<key>a-count</key>\n\t<integer>3</integer>\n"
        "</dict>\n</plist>\n";
    const std::vector<uint8_t> want_dict = tlv(0xb0, join({
        entry("a-count", tlv(0x02, {3})),
        entry("application-identifier", text("TEAMID1234.com.example.test")),
        entry("com.apple.developer.icloud-services", tlv(0x30, text("CloudKit"))),
        entry("get-task-allow", tlv(0x01, {0xff})),
    }));
    // [APPLICATION 16] { INTEGER 1, [CONTEXT 16] { the entries } }: over 127 bytes, so a long length.
    const std::vector<uint8_t> body = join({tlv(0x02, {1}), {want_dict[0], 0x81, want_dict[1]},
                                            std::vector<uint8_t>(want_dict.begin() + 2, want_dict.end())});
    std::vector<uint8_t> want = {0x70, 0x81, static_cast<uint8_t>(body.size())};
    want.insert(want.end(), body.begin(), body.end());
    check(want_dict[1] == want_dict.size() - 2 && want_dict.size() - 2 > 127 && body.size() < 256,
          "the expected DER is laid out as the test means it");

    auto cd = build_codedir(0x20400, 2, "com.example.test", true, "TEAMID1234", true);
    auto xml_only = build_thin_macho(build_superblob({{0, cd}, {5, build_blob(0xfade7171, xml, strlen(xml))}}));
    int fd = make_memfd(xml_only);
    cp::ParsedSig sig{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig) && sig.ents && !sig.der && sig.der_len == 0,
          "a signature with XML entitlements only parses without a DER blob");
    if (fd >= 0) close(fd);
    check(cp::add_der_entitlements(&sig), "XML-only entitlements get a DER form");
    check(sig.der && sig.der_len == 8 + want.size() && cp::be32(sig.der) == 0xfade7172 &&
              cp::be32(sig.der + 4) == sig.der_len && memcmp(sig.der + 8, want.data(), want.size()) == 0,
          "the DER form is a blob of the entitlements, keys in order");
    check(sig.ents_len == 8 + strlen(xml) && memcmp(sig.ents + 8, xml, strlen(xml)) == 0,
          "the XML blob stays as the signature has it");
    const uint8_t* first = sig.der;
    check(!cp::add_der_entitlements(&sig) && sig.der == first, "a DER blob is not made twice");
    cp::free_parsed_sig(&sig);

    const char* der = "SIGNERS";
    auto both = build_thin_macho(build_superblob({
        {0, cd},
        {5, build_blob(0xfade7171, xml, strlen(xml))},
        {7, build_blob(0xfade7172, der, strlen(der))},
    }));
    fd = make_memfd(both);
    cp::ParsedSig sig_both{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &sig_both) && !cp::add_der_entitlements(&sig_both) &&
              sig_both.der_len == 8 + strlen(der) && memcmp(sig_both.der + 8, der, strlen(der)) == 0,
          "a signature's own DER entitlements are kept");
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&sig_both);

    for (const char* bad : {"<plist><dict><key>k</key><data>AAAA</data></dict></plist>",
                            "<plist><dict><key>k</key><true/>", "<plist><array/></plist>", ""}) {
      auto img = build_thin_macho(build_superblob({{0, cd}, {5, build_blob(0xfade7171, bad, strlen(bad))}}));
      fd = make_memfd(img);
      cp::ParsedSig sig_bad{};
      check(fd >= 0 && cp::parse_macho_signature(fd, &sig_bad) && !cp::add_der_entitlements(&sig_bad) &&
                !sig_bad.der && sig_bad.der_len == 0,
            "XML entitlements with no DER form get none");
      if (fd >= 0) close(fd);
      cp::free_parsed_sig(&sig_bad);
    }

    // Room for the two blobs together, each rounded up to 8 bytes as the cache keeps them:
    // one byte short and the XML stays alone.
    auto kept = [](size_t n) { return (n + 7u) & ~size_t{7}; };
    const size_t both_kept = kept(8 + strlen(xml)) + kept(8 + want.size());
    for (size_t room : {both_kept - 1, kept(8 + strlen(xml)), size_t{0}}) {
      fd = make_memfd(xml_only);
      cp::ParsedSig tight{};
      check(fd >= 0 && cp::parse_macho_signature(fd, &tight) && !cp::add_der_entitlements(&tight, room) &&
                !tight.der && tight.der_len == 0 && tight.ents_len == 8 + strlen(xml),
            "no DER form where it does not fit beside the XML, which stays");
      if (fd >= 0) close(fd);
      cp::free_parsed_sig(&tight);
    }
    fd = make_memfd(xml_only);
    cp::ParsedSig fits{};
    check(fd >= 0 && cp::parse_macho_signature(fd, &fits) && cp::add_der_entitlements(&fits, both_kept) &&
              fits.der_len == 8 + want.size(),
          "the DER form where the two just fit");
    if (fd >= 0) close(fd);
    cp::free_parsed_sig(&fits);

    cp::ParsedSig none{};
    check(!cp::add_der_entitlements(&none) && !cp::add_der_entitlements(nullptr),
          "no entitlements, no DER form");
  }

  // 10. read_superblob_code_limit(): the end of the range F_ADDFILESIGS_FOR_DYLD_SIM answers with.
  {
    // A CodeDirectory laid out the way the guest's own signer lays one out: the 88-byte version
    // 0x20400 header, the identifier string after it, then the hash slots, one per signing page.
    auto codedir = [](uint32_t limit, uint8_t page_shift = 12, uint8_t hash_type = 2,
                      uint32_t slots_override = 0xffffffffu) {
      const uint8_t hash_size = hash_type == 1 || hash_type == 3 ? 20
                               : hash_type == 4                  ? 48
                                                                 : 32;
      const uint32_t page = 1u << page_shift;
      const uint32_t slots = (limit + page - 1) / page;
      const char* ident = "com.apple.dyld_sim";
      const uint32_t hdr = 88, ident_len = static_cast<uint32_t>(strlen(ident)) + 1;
      const uint32_t hash_off = hdr + ident_len;
      std::vector<uint8_t> cd(hash_off + slots * hash_size, 0);
      put_be32(cd, 0, 0xfade0c02);
      put_be32(cd, 4, static_cast<uint32_t>(cd.size()));
      put_be32(cd, 8, 0x20400);
      put_be32(cd, 16, hash_off);
      put_be32(cd, 20, hdr);
      put_be32(cd, 24, 0);
      put_be32(cd, 28, slots_override == 0xffffffffu ? slots : slots_override);
      put_be32(cd, 32, limit);
      cd[36] = hash_size;
      cd[37] = hash_type;
      cd[39] = page_shift;
      memcpy(cd.data() + hdr, ident, ident_len);
      return cd;
    };

    // dyld_sim's own shape: a 702368-byte file whose signature sits at 682736.
    auto sb = build_superblob({{0, codedir(682736)}});
    std::vector<uint8_t> img(682736 + sb.size(), 0);
    memcpy(img.data() + 682736, sb.data(), sb.size());
    int fd = make_memfd(img);
    uint32_t end = 0;
    check(fd >= 0 &&
              cp::read_superblob_code_limit(fd, 682736, static_cast<uint32_t>(sb.size()), &end),
          "read_superblob_code_limit reads the blob dyld_sim passes");
    check(end == 684032, "read_superblob_code_limit rounds the end up to the signing page");
    check(!cp::read_superblob_code_limit(fd, 682736, 12, &end),
          "read_superblob_code_limit rejects a size short of the blob");
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb.size()), &end),
          "read_superblob_code_limit rejects an offset that holds no signature");
    if (fd >= 0) close(fd);

    auto sb_unaligned = build_superblob({{0, codedir(5000)}});
    fd = make_memfd(sb_unaligned);
    end = 0;
    check(cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_unaligned.size()), &end) &&
              end == 8192,
          "read_superblob_code_limit rounds an unaligned code limit");
    if (fd >= 0) close(fd);

    auto sb_16k = build_superblob({{0, codedir(70000, 14)}});
    fd = make_memfd(sb_16k);
    end = 0;
    check(cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_16k.size()), &end) &&
              end == 81920,
          "read_superblob_code_limit rounds to a 16 KiB signing page");
    if (fd >= 0) close(fd);

    auto ents_only = build_superblob({{5, build_blob(0xfade7171, "<plist/>", 8)}});
    fd = make_memfd(ents_only);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(ents_only.size()), &end),
          "read_superblob_code_limit rejects a superblob with no CodeDirectory");
    if (fd >= 0) close(fd);

    auto sb_zero = build_superblob({{0, codedir(0)}});
    fd = make_memfd(sb_zero);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_zero.size()), &end),
          "read_superblob_code_limit rejects a code limit of zero");
    if (fd >= 0) close(fd);

    auto sb_bad_page = build_superblob({{0, codedir(4096, 9)}});
    fd = make_memfd(sb_bad_page);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_bad_page.size()), &end),
          "read_superblob_code_limit rejects an unsupported signing page shift");
    if (fd >= 0) close(fd);

    auto bad_hash = codedir(4096);
    bad_hash[36] = 20;  // SHA-256 named with a SHA-1 digest size
    auto sb_bad_hash = build_superblob({{0, bad_hash}});
    fd = make_memfd(sb_bad_hash);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_bad_hash.size()), &end),
          "read_superblob_code_limit rejects a hash size that is not the type's");
    if (fd >= 0) close(fd);

    auto sb_bad_slots = build_superblob({{0, codedir(4096, 12, 2, 100)}});
    fd = make_memfd(sb_bad_slots);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_bad_slots.size()), &end),
          "read_superblob_code_limit rejects code slots that do not fit the directory");
    if (fd >= 0) close(fd);

    auto sb_no_slots = build_superblob({{0, codedir(4096, 12, 2, 0)}});
    fd = make_memfd(sb_no_slots);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_no_slots.size()), &end),
          "read_superblob_code_limit rejects a range the hash slots do not cover");
    if (fd >= 0) close(fd);

    std::vector<uint8_t> short_cd(44, 0);
    put_be32(short_cd, 0, 0xfade0c02);
    put_be32(short_cd, 4, 44);
    put_be32(short_cd, 32, 4096);
    auto sb_short = build_superblob({{0, short_cd}});
    fd = make_memfd(sb_short);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_short.size()), &end),
          "read_superblob_code_limit rejects a CodeDirectory shorter than its header");
    if (fd >= 0) close(fd);

    auto sb_count = build_superblob({{0, codedir(4096)}}, 1000);
    fd = make_memfd(sb_count);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_count.size()), &end),
          "read_superblob_code_limit rejects an index count that does not fit the blob");
    if (fd >= 0) close(fd);

    // A readable primary next to an alternate that is damaged: the alternate is a CodeDirectory
    // slot by its index type, so a damaged one fails the whole signature.
    auto sb_two = build_superblob({{0, codedir(4096, 12, 1)}, {0x1000, codedir(4096)}});
    fd = make_memfd(sb_two);
    end = 0;
    check(cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_two.size()), &end) &&
              end == 4096,
          "read_superblob_code_limit accepts SHA-1 and SHA-256 CodeDirectories that agree");
    if (fd >= 0) close(fd);

    auto bad_magic = codedir(4096);
    put_be32(bad_magic, 0, 0xfade0c01);  // a CodeDirectory slot holding another blob
    auto sb_bad_magic = build_superblob({{0, codedir(4096)}, {0x1000, bad_magic}});
    fd = make_memfd(sb_bad_magic);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_bad_magic.size()), &end),
          "read_superblob_code_limit rejects a damaged alternate CodeDirectory");
    if (fd >= 0) close(fd);

    auto sb_split = build_superblob({{0, codedir(4096)}, {0x1000, codedir(8192)}});
    fd = make_memfd(sb_split);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_split.size()), &end),
          "read_superblob_code_limit rejects CodeDirectories that disagree on the range");
    if (fd >= 0) close(fd);

    auto sb_out_of_bounds = build_superblob({{0, codedir(4096)}, {0x1000, codedir(4096)}});
    // Index entry 1 names a CodeDirectory whose offset points past the end of the blob.
    put_be32(sb_out_of_bounds, 24, static_cast<uint32_t>(sb_out_of_bounds.size()));
    fd = make_memfd(sb_out_of_bounds);
    check(!cp::read_superblob_code_limit(fd, 0, static_cast<uint32_t>(sb_out_of_bounds.size()), &end),
          "read_superblob_code_limit rejects a CodeDirectory slot past the end of the blob");
    if (fd >= 0) close(fd);
  }


  printf("codesigntest: %s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}
