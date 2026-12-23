// SPDX-License-Identifier: GPL-3.0-or-later

// The DER form of entitlements that a signature has as XML only.
//
// A signature has its entitlements twice: as an XML property list (0xfade7171) and in DER
// (0xfade7172). A signer from before the DER form was required writes the XML alone, and
// there are apps about that were signed so. XNU answers CS_OPS_DER_ENTITLEMENTS_BLOB for
// such a signature too: with the DER that AMFI made of the XML when it took the signature
// in (bsd/kern/kern_proc.c, csops_internal: where the signature has no DER blob, the
// entitlements object's "transmuted" one). iOS's Security reads a task's entitlements
// from that answer and not from the XML, so a process told of no DER has none at all:
// SecTaskCopyValueForEntitlement finds nothing, and CloudKit ends an app that the XML
// entitles to it.
//
// The encoding is the installer's (guest/installer/adhoc_sign.h, checked there against
// what codesign(1) writes): keys in order, booleans, integers, strings, arrays and
// dictionaries. A property list with anything else in it, or one that does not parse, has
// no DER form, as before.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "../guest/installer/adhoc_sign.h"
#include "codesign_parse.h"

namespace idroid::trap::codesign_parse {

// Gives a signature that has XML entitlements and no DER ones the DER form of the XML.
// room: how many bytes the two blobs may take together, each rounded up to 8 as the
// signature cache keeps them; a DER form that does not fit beside the XML is not made, so
// that it never costs a signature the XML it came with. False where there is none to give:
// s is as it was.
inline bool add_der_entitlements(ParsedSig* s, size_t room = SIZE_MAX) {
  if (!s || !s->ents || s->ents_len <= 8 || s->der) return false;
  struct AdhocPlistVal* dict = nullptr;
  if (!adhoc_plist_parse_xml(s->ents + 8, s->ents_len - 8, &dict)) return false;
  adhoc_plist_sort(dict);
  uint8_t *xml = nullptr, *der = nullptr;
  size_t xml_len = 0, der_len = 0;
  const bool emitted = adhoc_plist_emit(dict, &xml, &xml_len, &der, &der_len);
  adhoc_plist_free(dict);
  free(xml);
  if (!emitted) return false;
  auto kept = [](size_t n) { return (n + 7u) & ~size_t{7}; };
  uint8_t* blob = nullptr;
  if (der_len <= kMaxSigBytes - 8 && kept(s->ents_len) <= room && kept(8 + der_len) <= room - kept(s->ents_len))
    blob = static_cast<uint8_t*>(malloc(8 + der_len));
  if (blob) {
    const uint32_t len = static_cast<uint32_t>(8 + der_len);
    const uint8_t head[8] = {0xfa, 0xde, 0x71, 0x72, static_cast<uint8_t>(len >> 24),
                             static_cast<uint8_t>(len >> 16), static_cast<uint8_t>(len >> 8),
                             static_cast<uint8_t>(len)};
    memcpy(blob, head, 8);
    memcpy(blob + 8, der, der_len);
    s->der = blob;
    s->der_len = len;
  }
  free(der);
  return blob != nullptr;
}

}  // namespace idroid::trap::codesign_parse
