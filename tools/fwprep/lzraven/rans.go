// SPDX-License-Identifier: GPL-2.0-or-later

package lzraven

import "encoding/binary"

const (
	probBits  = 14
	probScale = 1 << probBits
	probMask  = probScale - 1

	ransLow = 1 << 32 // the least a normalized state is
)

// cdf is an inclusive cumulative distribution of 16 symbols, its last entry always
// probScale: 16-bit lanes, four to a word, the first in the low bits. An entry takes 15 bits,
// so that lanes are compared, added and subtracted a word at a time without a carry into the
// next one.
type cdf [4]uint64

const (
	lanes    = 0x0001_0001_0001_0001 // times a 16-bit value: that value in every lane
	laneTops = 0x8000 * lanes
)

// at is entry i.
func (c *cdf) at(i uint) uint64 { return c[i>>2&3] >> (i & 3 * 16) & 0xffff }

func makeCDF(entries [16]uint16) (c cdf) {
	for i, v := range entries {
		c[i/4] |= uint64(v) << (i % 4 * 16)
	}
	return c
}

// The bounds an entry adapts between: entry j never leaves [32*(j+1), probScale-32*(15-j)].
var cdfLow, cdfHigh = func() (lo, hi [16]uint16) {
	for j := range uint16(16) {
		lo[j], hi[j] = 32*(j+1), probScale-32*(15-j)
	}
	return lo, hi
}()

var lowWords, highWords = makeCDF(cdfLow), makeCDF(cdfHigh)

// ransDecoder reads the eight interleaved rANS states of a coded block, each operation from
// the next of them in turn, refilled from a forward stream of little-endian 32-bit words.
//
// Reading past the last word gives zeros and sets short, which finish reports: what is
// decoded of such a block is thrown away, and every symbol of it still fills output, so that
// the block's loop ends.
type ransDecoder struct {
	states [8]uint64
	slot   uint
	words  []byte // what is left to read
	short  bool
}

// start sets the states up from a block's payload. State 0 is the first word; the others are
// unpacked from it, one after the other: 32 low bits, a 5-bit count, that many high bits
// below a leading one.
func (d *ransDecoder) start(payload []byte) bool {
	if len(payload) < 4 || len(payload)%4 != 0 {
		return false
	}
	d.words, d.short, d.slot = payload[4:], false, 0
	d.states[0] = uint64(binary.LittleEndian.Uint32(payload))
	for i := 1; i < 8; i++ {
		lo := d.bypassFrom(0, 32)
		k := uint(d.bypassFrom(0, 5))
		hi := d.bypassFrom(0, k)
		d.states[i] = (1<<k|hi)<<32 | lo
	}
	return !d.short
}

// refill is the state x with the next word below it.
func (d *ransDecoder) refill(x uint64) uint64 {
	if len(d.words) < 4 {
		d.short = true
		return x << 32
	}
	w := binary.LittleEndian.Uint32(d.words)
	d.words = d.words[4:]
	return x<<32 | uint64(w)
}

func (d *ransDecoder) bypassFrom(slot, bits uint) uint64 {
	if bits == 0 {
		return 0
	}
	x := d.states[slot&7]
	if x < ransLow {
		x = d.refill(x)
	}
	d.states[slot&7] = x >> bits
	return x & (1<<bits - 1)
}

// bypass is a plain number of up to 32 bits. One of no bits takes its turn all the same.
func (d *ransDecoder) bypass(bits uint) uint64 {
	s := d.slot
	d.slot = s + 1
	return d.bypassFrom(s, bits)
}

// bit decodes a binary symbol whose probability of being set is *prob, and adapts that.
func (d *ransDecoder) bit(prob *uint16) bool {
	s := d.slot & 7
	d.slot++
	x := d.states[s]
	if x < ransLow {
		x = d.refill(x)
	}
	p, r := uint64(*prob), x&probMask
	if r < p {
		d.states[s] = p*(x>>probBits) + r
		*prob += (probScale - *prob) >> 5
		return true
	}
	d.states[s] = (probScale-p)*(x>>probBits) + r - p
	*prob -= *prob >> 5
	return false
}

// symbol decodes one of 16 and adapts the distribution at the rate (6 or 7): the entries
// below the symbol move towards their low bound and the others towards their high bound, by
// 1/2^rate of the distance, rounded up.
func (d *ransDecoder) symbol(c *cdf, rate uint) uint {
	s := d.slot & 7
	d.slot++
	x := d.states[s]
	if x < ransLow {
		x = d.refill(x)
	}
	r := x & probMask

	// The top bit of each lane: whether the entry is at most r. The symbol is their number.
	at := r*lanes | laneTops
	c0, c1, c2, c3 := c[0], c[1], c[2], c[3]
	t0, t1, t2, t3 := (at-c0)&laneTops, (at-c1)&laneTops, (at-c2)&laneTops, (at-c3)&laneTops
	sym := uint((t0>>15 + t1>>15 + t2>>15 + t3>>15) * lanes >> 48)

	var cum uint64
	if sym != 0 {
		cum = c.at(sym - 1)
	}
	d.states[s] = (c.at(sym)-cum)*(x>>probBits) + r - cum

	round := uint64(1)<<rate - 1
	keep := (0xffff >> rate) * uint64(lanes)
	round *= lanes
	c[0] = adapt(c0, t0, lowWords[0], highWords[0], round, keep, rate)
	c[1] = adapt(c1, t1, lowWords[1], highWords[1], round, keep, rate)
	c[2] = adapt(c2, t2, lowWords[2], highWords[2], round, keep, rate)
	c[3] = adapt(c3, t3, lowWords[3], highWords[3], round, keep, rate)
	return sym
}

// adapt is four entries moved: those whose lane is marked in below towards low, the others
// towards high.
func adapt(c, below, low, high, round, keep uint64, rate uint) uint64 {
	mask := below - below>>15 | below // 0xffff in the marked lanes
	down := (c - low + round) & mask
	up := (high - c + round) &^ mask
	return c - down>>rate&keep + up>>rate&keep
}

// finish writes the block's last 32 bytes, which are the states' low halves, and is whether
// the payload was used up exactly and the states are drained.
func (d *ransDecoder) finish(tail []byte) bool {
	if d.short || len(d.words) != 0 {
		return false
	}
	for i, x := range d.states {
		if x>>32 != 1 {
			return false
		}
		binary.LittleEndian.PutUint32(tail[4*i:], uint32(x))
	}
	return true
}
