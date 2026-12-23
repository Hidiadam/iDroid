// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the Mach-O command table walk (kernel/macho.h): a file's header may claim
// any ncmds and sizeofcmds, but the commands are never read past the table or the file.
// XNU's parse_machfile refuses a command whose cmdsize is shorter than a load_command or
// runs past the table, and a table that does not lie inside the file; ikernel's loader
// reads the same file, so it refuses them too instead of reading (or allocating) whatever
// the header says.
//   scripts/test-host.sh
#include <cstdio>
#include <cstring>

#include "../../kernel/macho.h"

using namespace idroid;

static int failures;

static void expect(bool got, bool want, const char* what) {
  if (got != want) {
    fprintf(stderr, "FAIL %s: %d, want %d\n", what, got, want);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

int main() {
  // The header's fields, in Mach-O order.
  uint8_t hdr[macho::kHeaderSize] = {};
  put32(hdr + 0, macho::kMagic64);
  put32(hdr + 4, macho::kCpuTypeArm64);
  put32(hdr + 8, 2);
  put32(hdr + 12, 2 /* MH_EXECUTE */);
  put32(hdr + 16, 2);
  put32(hdr + 20, 88);
  put32(hdr + 24, 0x00200085);
  macho::Header h = macho::parse_header(hdr);
  expect(h.magic == macho::kMagic64, true, "header magic");
  expect(h.cputype == macho::kCpuTypeArm64, true, "header cputype");
  expect(h.cpusubtype == 2, true, "header cpusubtype");
  expect(h.filetype == 2, true, "header filetype");
  expect(h.ncmds == 2, true, "header ncmds");
  expect(h.sizeofcmds == 88, true, "header sizeofcmds");
  expect(h.flags == 0x00200085, true, "header flags");

  // The command table has to be in the file: header + sizeofcmds <= file size.
  expect(macho::commands_in_file(0, macho::kHeaderSize), true, "empty table in file");
  expect(macho::commands_in_file(88, macho::kHeaderSize + 88), true, "table ends at file end");
  expect(macho::commands_in_file(88, macho::kHeaderSize + 87), false, "table past file end");
  expect(macho::commands_in_file(0, macho::kHeaderSize - 1), false, "no room for the header");

  // A two-command table: a segment (0x19, 72 bytes) and a thread (0x5, 16 bytes).
  uint8_t cmds[88] = {};
  put32(cmds + 0, 0x19);
  put32(cmds + 4, 72);
  put32(cmds + 72, 0x5);
  put32(cmds + 76, 16);
  uint32_t cmd = 0, size;

  size = macho::command_at(cmds, sizeof cmds, 0, &cmd);
  expect(size == 72 && cmd == 0x19, true, "first command");
  size = macho::command_at(cmds, sizeof cmds, 72, &cmd);
  expect(size == 16 && cmd == 0x5, true, "second command");
  size = macho::command_at(cmds, sizeof cmds, 88, &cmd);
  expect(size == 0, true, "no command at the table end");
  size = macho::command_at(cmds, sizeof cmds, 89, &cmd);
  expect(size == 0, true, "no command past the table end");

  // A cmdsize shorter than the command header, or one that straddles the table end, is
  // refused (it would read past the table otherwise).
  put32(cmds + 76, 0);
  expect(macho::command_at(cmds, sizeof cmds, 72, &cmd) == 0, true, "zero cmdsize");
  put32(cmds + 76, 4);
  expect(macho::command_at(cmds, sizeof cmds, 72, &cmd) == 0, true, "cmdsize below a header");
  put32(cmds + 76, 17);
  expect(macho::command_at(cmds, sizeof cmds, 72, &cmd) == 0, true, "cmdsize past the table end");
  put32(cmds + 76, 16);
  expect(macho::command_at(cmds, sizeof cmds, 72, &cmd) == 16, true, "cmdsize to the table end");
  // A huge cmdsize must not wrap.
  put32(cmds + 76, 0xFFFFFFF8u);
  expect(macho::command_at(cmds, sizeof cmds, 72, &cmd) == 0, true, "cmdsize that wraps");

  // A table too short to hold even a command header.
  expect(macho::command_at(cmds, 4, 0, &cmd) == 0, true, "table below a command header");

  // An encryption-info command: cmd, cmdsize, cryptoff, cryptsize, cryptid (and four
  // bytes of padding in the 64-bit one). Only cryptid 1 over a range of bytes is code
  // the App Store encrypted; XNU fails that exec with EAUTH when it has no keys.
  uint8_t enc[24] = {};
  put32(enc + 0, macho::kEncryptionInfo64);
  put32(enc + 4, 24);
  put32(enc + 8, 0xEB000);
  put32(enc + 12, 0x1000);
  auto crypt = [&](uint32_t id, uint32_t size = 24) {
    put32(enc + 16, id);
    return macho::encrypted_errno(enc, size);
  };
  expect(crypt(0) == 0, true, "cryptid 0 runs: the IPA was decrypted");
  expect(crypt(1) == 80, true, "cryptid 1 over a range is EAUTH");
  expect(crypt(1, 20) == 80, true, "the 32-bit command is read the same");
  expect(crypt(0x10) == 0, true, "the null decrypter's cryptid loads as it is");
  expect(crypt(2) == 88, true, "another cryptid is a bad Mach-O");
  expect(crypt(0xFFFFFFFFu) == 88, true, "cryptid of all ones is a bad Mach-O");
  expect(crypt(1, 19) == 88, true, "a command too short for its fields is a bad Mach-O");
  expect(crypt(0, 8) == 88, true, "a bare command header is a bad Mach-O");
  uint32_t at = 0, len = 0;
  put32(enc + 16, 1);
  expect(macho::encrypted_errno(enc, 24, &at, &len) == 80 && at == 0xEB000 && len == 0x1000, true,
         "the encrypted range is reported");
  put32(enc + 12, 0);
  expect(crypt(1) == 0, true, "cryptid 1 over no bytes runs");

  if (failures) {
    fprintf(stderr, "machotest: %d failed\n", failures);
    return 1;
  }
  printf("machotest: all ok\n");
  return 0;
}
