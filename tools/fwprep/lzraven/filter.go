// SPDX-License-Identifier: GPL-2.0-or-later

package lzraven

import "encoding/binary"

// unfilter undoes what the encoder did to the code in out[start:], where branch targets were
// made absolute so that calls of one function repeat. Positions count from the stream's
// start. A block of less than minCoded bytes is never filtered, whatever its flags say.
func unfilter(out []byte, start int, flags uint32) {
	if len(out)-start < minCoded {
		return
	}
	if flags&flagX86 != 0 {
		unfilterX86(out, start)
	}
	if flags&flagARM64 != 0 {
		unfilterARM64(out, start+int(flags>>10&3))
	}
}

// signed is the low bits of v, sign-extended to 32.
func signed(v uint32, bits uint) uint32 {
	return uint32(int32(v<<(32-bits)) >> (32 - bits))
}

// unfilterX86 undoes it for CALL and JMP: the target is 25 bits, big-endian, the top one
// in the last byte, which is 0 or 0xff.
func unfilterX86(out []byte, i int) {
	for i < len(out)-4 {
		if out[i]&0xfe != 0xe8 {
			i++
			continue
		}
		b := out[i+1 : i+5]
		if b[3] == 0 || b[3] == 0xff {
			v := binary.BigEndian.Uint32(b)>>8 | uint32(b[3]&1)<<24
			binary.LittleEndian.PutUint32(b, signed(v-uint32(i+1), 25))
		}
		i += 4
	}
}

// unfilterARM64 undoes it for BL and ADRP, one instruction every four bytes from i.
func unfilterARM64(out []byte, i int) {
	for ; i+4 <= len(out); i += 4 {
		w := binary.LittleEndian.Uint32(out[i:])
		switch {
		case w&0xfc00_0000 == 0x9400_0000: // BL, where the top three bits of 26 agree
			if t := w >> 23 & 7; t != 0 && t != 7 {
				continue
			}
			w = 0x9400_0000 | signed(w-uint32(i>>2), 24)&0x03ff_ffff
		case w&0x9f00_0000 == 0x9000_0000: // ADRP: 20 bits of page number, in linear order
			t := w >> 22 & 3
			if t != 0 && t != 3 {
				continue
			}
			v := w>>29&3<<18 | t&1<<17 | w>>5&0x1_ffff
			v = signed(v-uint32(i>>12), 20)
			w = w&0x9f00_001f | v&3<<29 | v>>2&0x7_ffff<<5
		default:
			continue
		}
		binary.LittleEndian.PutUint32(out[i:], w)
	}
}
