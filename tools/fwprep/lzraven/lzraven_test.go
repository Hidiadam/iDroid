// SPDX-License-Identifier: GPL-2.0-or-later

package lzraven

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"testing"
)

// The streams in testdata are these samples as liblzraven-rs's encoder writes them
// (`lzraven encode --bcj FILTER --phase N`): nothing in them is Apple's.
var samples = []struct {
	name string
	data func() []byte
}{
	{"byte", func() []byte { return []byte{0x5a} }},
	{"noise", func() []byte { return new(noise).bytes(300) }}, // a stored block
	{"text", func() []byte { return text(9000) }},
	{"mixed", func() []byte { return mixed(40000) }},
	{"blocks", func() []byte { // three blocks, and distances over the first
		b := append(mixed(6000), make([]byte, 700<<10)...)
		b = append(b, text(3000)...)
		return append(append(b, bytes.Repeat([]byte("iDroid"), 60000)...), b[:5000]...)
	}},
	{"arm64", func() []byte { return arm64(12000, 0) }},
	{"arm64-phase2", func() []byte { return arm64(12000, 2) }},
	{"x86", func() []byte { return x86(12000) }},
	{"both", func() []byte { return append(arm64(6000, 0), x86(6000)...) }},
}

// noise is a generator that stays the same whatever math/rand does.
type noise uint64

func (n *noise) next(limit int) int {
	*n = *n*6364136223846793005 + 1442695040888963407
	return int(uint64(*n>>33) % uint64(limit))
}

func (n *noise) bytes(count int) []byte {
	b := make([]byte, count)
	for i := range b {
		b[i] = byte(n.next(256))
	}
	return b
}

func text(count int) (b []byte) {
	words := []string{"kernel", "port", "message", "surface", "launch", "the", "of", "a", "is", "root"}
	n := noise(1)
	for len(b) < count {
		b = fmt.Appendf(b, "%s %d ", words[n.next(len(words))], n.next(50))
	}
	return b[:count]
}

// mixed has runs, noise and copies from any distance, some of them with a byte changed.
func mixed(count int) (b []byte) {
	n := noise(2)
	b = n.bytes(8)
	for len(b) < count {
		switch n.next(4) {
		case 0:
			b = append(b, n.bytes(1+n.next(30))...)
		case 1:
			b = append(b, bytes.Repeat([]byte{byte(n.next(256))}, 1+n.next(500))...)
		default:
			far := 1 + n.next(min(len(b), 4<<(3*n.next(5))))
			for range 1 + n.next(120) {
				b = append(b, b[len(b)-far])
			}
			b[len(b)-1] ^= byte(n.next(2) << 4)
		}
	}
	return b[:count]
}

func arm64(count, skew int) []byte {
	n := noise(3)
	b := make([]byte, skew)
	for len(b) < count {
		at, w := len(b), uint32(0xd503201f)
		switch n.next(4) {
		case 0: // BL to one of a few functions, before or after
			w = 0x94000000 | uint32((n.next(8)*1000-at)>>2)&0x3ffffff
		case 1: // ADRP of one of a few pages
			page := uint32(n.next(4)*3-6) - uint32(at>>12)
			w = 0x90000000 | page&3<<29 | page>>2&0x7ffff<<5 | uint32(n.next(4))
		case 2:
			w = 0xf9400000 | uint32(n.next(64))<<10
		}
		b = binary.LittleEndian.AppendUint32(b, w)
	}
	return b[:count]
}

func x86(count int) (b []byte) {
	n := noise(4)
	for len(b) < count {
		b = append(b, 0x48, 0x89, byte(0xc0+n.next(8)))
		if op := n.next(3); op < 2 {
			b = append(b, byte(0xe8+op))
			b = binary.LittleEndian.AppendUint32(b, uint32(n.next(8)*1000-len(b)-4))
		}
	}
	return b[:count]
}

func stream(t testing.TB, name string) []byte {
	b, err := os.ReadFile(filepath.Join("testdata", name+".rav"))
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestDecode(t *testing.T) {
	for _, s := range samples {
		t.Run(s.name, func(t *testing.T) {
			want, src := s.data(), stream(t, s.name)
			got := make([]byte, len(want)+100)
			n, err := Decode(got, src)
			if err != nil {
				t.Fatal(err)
			}
			if !bytes.Equal(got[:n], want) {
				t.Fatalf("%d bytes that differ from the sample's %d", n, len(want))
			}
			if n, err := Decode(got[:len(want)], append(src, "after"...)); n != len(want) || err != nil {
				t.Errorf("into a buffer of its size: %d, %v", n, err)
			}
			if _, err := Decode(got[:len(want)-1], src); !errors.Is(err, ErrTooLong) {
				t.Errorf("into a buffer a byte short: %v", err)
			}
		})
	}
}

// Every kind of block and filter is in the samples.
func TestSamplesCover(t *testing.T) {
	var flags, coded, blocks uint32
	for _, s := range samples {
		b := stream(t, s.name)[8:]
		for h := binary.LittleEndian.Uint32(b); h != 0; h = binary.LittleEndian.Uint32(b) {
			flags |= h & 0xfff
			coded |= ^h & flagStored
			blocks++
			b = b[4+h>>12:]
		}
	}
	if want := uint32(flagStored | flagARM64 | flagX86 | 2<<10); flags != want || coded == 0 || blocks <= uint32(len(samples)) {
		t.Errorf("flags %#x of %#x, coded %d, %d blocks", flags, want, coded, blocks)
	}
}

func TestDamaged(t *testing.T) {
	src := stream(t, "text")
	dst := make([]byte, 9000)
	for n := range src {
		if _, err := Decode(dst, src[:n]); !errors.Is(err, ErrCorrupt) {
			t.Fatalf("the first %d bytes: %v", n, err)
		}
	}
	bad := bytes.Clone(src)
	for i := range 8 {
		bad[i] ^= 1
		if _, err := Decode(dst, bad); !errors.Is(err, ErrCorrupt) {
			t.Errorf("header byte %d changed: %v", i, err)
		}
		bad[i] ^= 1
	}
	// Anything else may decode to other bytes, there being no checksum, but must return.
	for i := 8; i < len(src); i++ {
		for bit := range 8 {
			bad[i] ^= 1 << bit
			Decode(dst, bad)
			bad[i] ^= 1 << bit
		}
	}
}

// The packed distributions against the rule written out, an entry at a time.
func TestSymbol(t *testing.T) {
	n := noise(5)
	for _, start := range []cdf{uniform, literalCommands, matchCommands} {
		c := start
		var want [16]int
		for j := range want {
			want[j] = int(c.at(uint(j)))
		}
		for range 200000 {
			x := uint64(ransLow) + uint64(n.next(1<<30))
			rate := uint(6 + n.next(2))
			r, sym := int(x&probMask), 0
			for want[sym] <= r {
				sym++
			}
			low := 0
			if sym > 0 {
				low = want[sym-1]
			}
			state := uint64(want[sym]-low)*(x>>probBits) + uint64(r-low)
			for j := range 15 {
				if j < sym {
					want[j] += (32*(j+1) - want[j]) >> rate
				} else {
					want[j] += (probScale - 32*(15-j) + 1<<rate - 1 - want[j]) >> rate
				}
			}
			d := ransDecoder{states: [8]uint64{x}}
			if got := d.symbol(&c, rate); int(got) != sym || d.states[0] != state {
				t.Fatalf("symbol %d, state %#x; want %d, %#x", got, d.states[0], sym, state)
			}
			for j := range want {
				if int(c.at(uint(j))) != want[j] {
					t.Fatalf("entry %d is %d, not %d", j, c.at(uint(j)), want[j])
				}
			}
		}
	}
}

func FuzzDecode(f *testing.F) {
	for _, s := range samples {
		if s.name != "blocks" {
			f.Add(stream(f, s.name))
		}
	}
	f.Fuzz(func(t *testing.T, src []byte) {
		dst := make([]byte, 64<<10)
		if n, err := Decode(dst, src); err == nil && n > len(dst) {
			t.Errorf("%d bytes", n)
		}
	})
}

func BenchmarkDecode(b *testing.B) {
	src, dst := stream(b, "mixed"), make([]byte, 40000)
	b.SetBytes(int64(len(dst)))
	for b.Loop() {
		if _, err := Decode(dst, src); err != nil {
			b.Fatal(err)
		}
	}
}
