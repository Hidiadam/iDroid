// SPDX-License-Identifier: GPL-3.0-or-later

// Mach-O 64-bit headers and load commands, read as XNU's mach_loader.c reads them: a
// file's header states how many commands and how many bytes of them follow, but nothing
// is read past that table or past the file, and a command's cmdsize includes its own
// header.
#pragma once
#include <cstddef>
#include <cstdint>

namespace idroid::macho {

inline constexpr uint32_t kMagic64 = 0xFEEDFACF;       // MH_MAGIC_64
inline constexpr uint32_t kCpuTypeArm64 = 0x0100000C;  // CPU_TYPE_ARM64

// sizeof(mach_header_64) and sizeof(load_command).
inline constexpr uint32_t kHeaderSize = 32;
inline constexpr uint32_t kCommandHeaderSize = 8;

struct Header {
  uint32_t magic;
  uint32_t cputype;
  uint32_t cpusubtype;
  uint32_t filetype;
  uint32_t ncmds;
  uint32_t sizeofcmds;
  uint32_t flags;
};

// The fields of a 64-bit Mach-O header (kHeaderSize bytes).
inline Header parse_header(const uint8_t* b) {
  auto u32 = [b](size_t off) {
    uint32_t v;
    __builtin_memcpy(&v, b + off, sizeof v);
    return v;
  };
  return {u32(0), u32(4), u32(8), u32(12), u32(16), u32(20), u32(24)};
}

// Whether the command table of sizeofcmds bytes after the header lies inside a file of
// file_size bytes (XNU: "ensure header + sizeofcmds falls within the file").
inline bool commands_in_file(uint32_t sizeofcmds, uint64_t file_size) {
  return file_size >= kHeaderSize && sizeofcmds <= file_size - kHeaderSize;
}

// The load command at off in the table: its cmd, and its cmdsize as the result; 0 when
// it does not lie wholly inside the table, as XNU refuses one whose cmdsize is shorter
// than a command header or runs past the end.
inline uint32_t command_at(const uint8_t* cmds, uint32_t sizeofcmds, uint32_t off, uint32_t* cmd) {
  if (off > sizeofcmds || sizeofcmds - off < kCommandHeaderSize) return 0;
  uint32_t c, size;
  __builtin_memcpy(&c, cmds + off, sizeof c);
  __builtin_memcpy(&size, cmds + off + 4, sizeof size);
  if (size < kCommandHeaderSize || size > sizeofcmds - off) return 0;
  *cmd = c;
  return size;
}

// LC_ENCRYPTION_INFO and LC_ENCRYPTION_INFO_64 share their first five fields: cmd,
// cmdsize, cryptoff, cryptsize, cryptid.
inline constexpr uint32_t kEncryptionInfo = 0x21;
inline constexpr uint32_t kEncryptionInfo64 = 0x2C;
inline constexpr uint32_t kEncryptionInfoSize = 20;  // sizeof(encryption_info_command)

// What exec answers for a program with this encryption-info command (size is its
// cmdsize): 0 when it runs, else a Darwin errno. XNU (set_code_unprotect) passes cryptid
// 0, "not encrypted, just an empty load command", and a range of no bytes; calls any
// cryptid but 1 and 0x10 a bad Mach-O; and for cryptid 1 asks the App Store's decrypter
// for the range, which without the buyer's keys fails the exec with EAUTH ("Don't let
// the app run if it's encrypted but we failed to set up the decrypter"). No keys are
// ever here, so a range the App Store encrypted never runs: its bytes are not code.
// cryptid 0x10 asks for XNU's "null" decrypter instead; such a file loads as it is.
inline int encrypted_errno(const uint8_t* c, uint32_t size, uint32_t* off = nullptr,
                           uint32_t* len = nullptr) {
  if (size < kEncryptionInfoSize) return 88;  // EBADMACHO
  uint32_t cryptoff, cryptsize, cryptid;
  __builtin_memcpy(&cryptoff, c + 8, sizeof cryptoff);
  __builtin_memcpy(&cryptsize, c + 12, sizeof cryptsize);
  __builtin_memcpy(&cryptid, c + 16, sizeof cryptid);
  if (off) *off = cryptoff;
  if (len) *len = cryptsize;
  if (cryptid == 0 || cryptid == 0x10) return 0;
  if (cryptid != 1) return 88;  // EBADMACHO
  return cryptsize ? 80 /* EAUTH */ : 0;
}

}  // namespace idroid::macho
