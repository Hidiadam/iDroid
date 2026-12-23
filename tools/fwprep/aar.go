// SPDX-License-Identifier: GPL-3.0-or-later

package main

// Apple Archive streams, as an OTA update carries them (ota.go). This and ota.go are
// CarrySeed's (https://github.com/everettjf/carryseed, tools/fwprep at commit 4ad341d,
// GPL-3.0-or-later), changed to decode on any system. An entry is a header,
// "AA01" or "YAA1", a little-endian u16 header size, then fields: a three-letter key and a
// type letter, then the field's value. Blob fields (A, B, C) give only their sizes; the
// blobs follow the header in field order. The type letters are the field kinds of
// <AppleArchive/AADefs.h> (uint, string, blob, hash, timespec, flag); their encodings here
// were worked out from archives Apple's own aa(1) reads.
//
// The OTA's payload is such a stream cut into blocks, each compressed on its own ("pbz"
// and a letter for the algorithm): a big-endian u64 block size, then for each block its
// size unpacked and its size as stored, both big-endian u64s, then the stored bytes; a
// block stored at its own size is not compressed.

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"io"

	"idroid/tools/fwprep/lzraven"
)

type aaBlob struct {
	key  string
	size uint64
}

type aaEntry struct {
	typ     byte   // TYP: 'F' file, 'D' directory, 'L' symbolic link, 'M' metadata, ...
	op      byte   // YOP: in an OTA's outer archive, 'E' for a segment of the inner one
	path    string // PAT
	link    string // LNK
	label   string // LBL
	mode    uint32 // MOD, where hasMode
	hasMode bool
	blobs   []aaBlob
}

// size is the blob's size, 0 when the entry has none of that key.
func (e *aaEntry) size(key string) uint64 {
	for _, b := range e.blobs {
		if b.key == key {
			return b.size
		}
	}
	return 0
}

type aaReader struct {
	r       *bufio.Reader
	entry   *aaEntry
	next    int    // the entry's next unread blob
	left    uint64 // of that blob
	scratch []byte
}

func newAAReader(r io.Reader) *aaReader {
	return &aaReader{r: bufio.NewReaderSize(r, 1<<20)}
}

// Next is the next entry, io.EOF after the last; what is left of the last entry's blobs
// is skipped.
func (a *aaReader) Next() (*aaEntry, error) {
	if err := a.skipBlobs(); err != nil {
		return nil, err
	}
	var head [6]byte
	if _, err := io.ReadFull(a.r, head[:]); err != nil {
		if err == io.ErrUnexpectedEOF {
			return nil, fmt.Errorf("archive: truncated header")
		}
		return nil, err // io.EOF between entries
	}
	if m := string(head[:4]); m != "AA01" && m != "YAA1" {
		return nil, fmt.Errorf("archive: bad magic %q", m)
	}
	size := int(binary.LittleEndian.Uint16(head[4:]))
	if size < 6 {
		return nil, fmt.Errorf("archive: header size %d", size)
	}
	if cap(a.scratch) < size-6 {
		a.scratch = make([]byte, size-6)
	}
	h := a.scratch[:size-6]
	if _, err := io.ReadFull(a.r, h); err != nil {
		return nil, fmt.Errorf("archive: truncated header: %w", err)
	}
	e, err := parseAAHeader(h)
	if err != nil {
		return nil, err
	}
	a.entry, a.next, a.left = e, 0, 0
	if len(e.blobs) > 0 {
		a.left = e.blobs[0].size
	}
	return e, nil
}

func parseAAHeader(h []byte) (*aaEntry, error) {
	e := &aaEntry{}
	uint := func(b []byte) uint64 {
		var v uint64
		for i := len(b) - 1; i >= 0; i-- {
			v = v<<8 | uint64(b[i])
		}
		return v
	}
	for len(h) > 0 {
		if len(h) < 4 {
			return nil, fmt.Errorf("archive: truncated field")
		}
		key, kind := string(h[:3]), h[3]
		h = h[4:]
		var n int // the value's bytes
		switch kind {
		case '*':
		case '1', '2', '4', '8':
			n = int(kind - '0')
		case 'P':
			if len(h) < 2 {
				return nil, fmt.Errorf("archive: truncated %s", key)
			}
			l := int(binary.LittleEndian.Uint16(h))
			if len(h) < 2+l {
				return nil, fmt.Errorf("archive: truncated %s", key)
			}
			s := string(h[2 : 2+l])
			switch key {
			case "PAT":
				e.path = s
			case "LNK":
				e.link = s
			case "LBL":
				e.label = s
			}
			h = h[2+l:]
			continue
		case 'A', 'B', 'C':
			n = map[byte]int{'A': 2, 'B': 4, 'C': 8}[kind]
			if len(h) < n {
				return nil, fmt.Errorf("archive: truncated %s", key)
			}
			e.blobs = append(e.blobs, aaBlob{key, uint(h[:n])})
		case 'S':
			n = 8
		case 'T':
			n = 12
		case 'F':
			n = 4
		case 'G':
			n = 20
		case 'H':
			n = 32
		case 'I':
			n = 48
		case 'J':
			n = 64
		default:
			return nil, fmt.Errorf("archive: field %s of unknown type %q", key, kind)
		}
		if len(h) < n {
			return nil, fmt.Errorf("archive: truncated %s", key)
		}
		if kind >= '1' && kind <= '8' {
			v := uint(h[:n])
			switch key {
			case "TYP":
				e.typ = byte(v)
			case "YOP":
				e.op = byte(v)
			case "MOD":
				e.mode, e.hasMode = uint32(v), true
			}
		}
		h = h[n:]
	}
	return e, nil
}

// Blob reads the entry's blob of this key, which must not be before a blob read already.
func (a *aaReader) Blob(key string) (io.Reader, uint64, error) {
	e := a.entry
	for ; a.next < len(e.blobs); a.next++ {
		if e.blobs[a.next].key == key {
			b := &aaBlobReader{a}
			return b, a.left, nil
		}
		if _, err := io.CopyN(io.Discard, a.r, int64(a.left)); err != nil {
			return nil, 0, fmt.Errorf("archive: %s: %w", e.path, err)
		}
		if a.next+1 < len(e.blobs) {
			a.left = e.blobs[a.next+1].size
		}
	}
	return nil, 0, fmt.Errorf("archive: %s has no %s", e.path, key)
}

type aaBlobReader struct{ a *aaReader }

func (b *aaBlobReader) Read(p []byte) (int, error) {
	a := b.a
	if a.left == 0 {
		return 0, io.EOF
	}
	if uint64(len(p)) > a.left {
		p = p[:a.left]
	}
	n, err := a.r.Read(p)
	a.left -= uint64(n)
	if err == io.EOF && a.left > 0 {
		err = io.ErrUnexpectedEOF
	}
	return n, err
}

func (a *aaReader) skipBlobs() error {
	e := a.entry
	if e == nil {
		return nil
	}
	for ; a.next < len(e.blobs); a.next++ {
		if _, err := io.CopyN(io.Discard, a.r, int64(a.left)); err != nil {
			return fmt.Errorf("archive: %s: %w", e.path, err)
		}
		if a.next+1 < len(e.blobs) {
			a.left = e.blobs[a.next+1].size
		}
	}
	a.entry, a.left = nil, 0
	return nil
}

// blockDecoder unpacks a block of an algorithm, its letter, to dst's length exactly.
type blockDecoder func(algo byte, dst, src []byte) error

// decodeBlock knows the one algorithm the 27 systems' updates use.
func decodeBlock(algo byte, dst, src []byte) error {
	if algo != 'm' {
		return fmt.Errorf("no decoder for this compression")
	}
	n, err := lzraven.Decode(dst, src)
	if err == nil && n != len(dst) {
		err = fmt.Errorf("%d bytes of %d", n, len(dst))
	}
	return err
}

// No block of an update is larger; those of the Apple TV's are 8 MiB.
const maxPBZBlock = 64 << 20

// pbzReader unpacks a pbz stream: up to so many blocks at once, read in order. That many are
// also all it holds, those done and not yet read among them.
type pbzReader struct {
	blocks chan chan pbzBlock
	held   chan struct{} // a place for each block from its reading until the next one's turn
	stop   chan struct{}
	last   bool // a block is out: its place is given back with the next
	cur    []byte
	err    error
}

type pbzBlock struct {
	data []byte
	err  error
}

func newPBZReader(r io.Reader, decode blockDecoder, atOnce int) (*pbzReader, error) {
	var head [12]byte
	if _, err := io.ReadFull(r, head[:]); err != nil {
		return nil, fmt.Errorf("pbz: %w", err)
	}
	if string(head[:3]) != "pbz" {
		return nil, fmt.Errorf("pbz: bad magic %q", head[:4])
	}
	p := &pbzReader{
		blocks: make(chan chan pbzBlock, atOnce),
		held:   make(chan struct{}, atOnce),
		stop:   make(chan struct{}),
	}
	go func() {
		defer close(p.blocks)
		for {
			select {
			case p.held <- struct{}{}:
			case <-p.stop:
				return
			}
			// As many as there are places: this does not wait.
			out := make(chan pbzBlock, 1)
			src, size, err := nextPBZBlock(r)
			if err == io.EOF {
				return
			}
			p.blocks <- out
			if err != nil {
				out <- pbzBlock{err: fmt.Errorf("pbz: %w", err)}
				return
			}
			if len(src) == size {
				out <- pbzBlock{data: src}
				continue
			}
			go func() {
				dst := make([]byte, size)
				err := decode(head[3], dst, src)
				if err != nil {
					err = fmt.Errorf("pbz%c: %w", head[3], err)
				}
				out <- pbzBlock{dst, err}
			}()
		}
	}()
	return p, nil
}

// nextPBZBlock is a block as stored and its size unpacked, io.EOF after the last.
func nextPBZBlock(r io.Reader) ([]byte, int, error) {
	var head [16]byte
	if _, err := io.ReadFull(r, head[:]); err != nil {
		return nil, 0, err
	}
	size, stored := binary.BigEndian.Uint64(head[:8]), binary.BigEndian.Uint64(head[8:])
	if size > maxPBZBlock || stored > maxPBZBlock {
		return nil, 0, fmt.Errorf("block of %d bytes (%d stored)", size, stored)
	}
	src := make([]byte, stored)
	if _, err := io.ReadFull(r, src); err != nil {
		if err == io.EOF {
			err = io.ErrUnexpectedEOF
		}
		return nil, 0, err
	}
	return src, int(size), nil
}

func (p *pbzReader) Read(b []byte) (int, error) {
	for len(p.cur) == 0 {
		if p.err != nil {
			return 0, p.err
		}
		if p.last {
			p.last, p.cur = false, nil
			<-p.held
		}
		next, ok := <-p.blocks
		if !ok {
			p.err = io.EOF
			continue
		}
		block := <-next
		p.last, p.cur, p.err = true, block.data, block.err
		if block.err != nil {
			p.cur = nil
		}
	}
	n := copy(b, p.cur)
	p.cur = p.cur[n:]
	return n, nil
}

// Close ends the reading ahead. What it reads from is not to be used until it has ended.
func (p *pbzReader) Close() {
	close(p.stop)
	for range p.blocks {
	}
}
