// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"crypto/sha1"
	"crypto/sha256"
	"debug/macho"
	"encoding/binary"
	"fmt"
	"hash"
	"io/fs"
	"os"
	"path/filepath"
)

// The Metal client of an Apple TV is the watch's (scripts/build-gpu.sh), which differs only
// in the system it says it is for. dyld loads neither into the other's processes, so the
// app makes the TV's of the watch's it carries, rather than carry another copy.

const (
	platformTVOS    = 3
	platformWatchOS = 4

	lcCodeSignature = 0x1d
	lcBuildVersion  = 0x32

	csSuperBlob     = 0xfade0cc0
	csCodeDirectory = 0xfade0c02
	csInfoSlot      = 1 // the special slot of Info.plist's hash
)

func tvGraphicsCmd(args []string) error {
	if len(args) != 2 {
		usage()
	}
	return tvGraphics(args[0], args[1])
}

// tvGraphics makes the bundle `to` of the watch's bundle `from`. Files that are as they
// should be are left alone, so that the system's caches of them last.
func tvGraphics(from, to string) error {
	info, err := os.ReadFile(filepath.Join(from, "Info.plist"))
	if err != nil {
		return err
	}
	watch, tv := []byte("<string>WatchOS</string>"), []byte("<string>AppleTVOS</string>")
	if bytes.Count(info, watch) != 1 {
		return fmt.Errorf("%s is not a watch's bundle", from)
	}
	info = bytes.Replace(info, watch, tv, 1)

	want := map[string]bool{}
	err = filepath.WalkDir(from, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(from, path)
		if err != nil {
			return err
		}
		want[rel] = true
		if d.IsDir() {
			dir := filepath.Join(to, rel)
			if err := os.MkdirAll(dir, 0o755); err != nil {
				return err
			}
			return os.Chmod(dir, 0o755) // whatever the app's umask: backboardd is not root
		}
		b, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		mode := fs.FileMode(0o644)
		switch rel {
		case "Info.plist":
			b = info
		case "reims-graphics":
			mode = 0o755
			if err := retarget(b, platformWatchOS, platformTVOS, info); err != nil {
				return fmt.Errorf("%s: %w", path, err)
			}
		}
		return replaceFile(filepath.Join(to, rel), b, mode)
	})
	if err != nil {
		return err
	}
	// What an earlier build's had and this one's has not (wire-version-N).
	return filepath.WalkDir(to, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if rel, err := filepath.Rel(to, path); err != nil || d.IsDir() || want[rel] {
			return err
		}
		return os.Remove(path)
	})
}

// replaceFile gives the file these contents, whole or not at all.
func replaceFile(path string, b []byte, mode fs.FileMode) error {
	if old, err := os.ReadFile(path); err == nil && bytes.Equal(old, b) {
		return os.Chmod(path, mode)
	}
	tmp := path + ".new"
	if err := os.WriteFile(tmp, b, mode); err != nil {
		return err
	}
	if err := os.Chmod(tmp, mode); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// retarget changes the platform a thin 64-bit Mach-O is built for, in place, and makes its ad
// hoc signature good again: the hashes of the page changed and of the new Info.plist.
func retarget(b []byte, from, to uint32, info []byte) error {
	f, err := macho.NewFile(bytes.NewReader(b))
	if err != nil {
		return err
	}
	le := binary.LittleEndian
	at, changed, sig := 32, -1, []byte(nil)
	for _, l := range f.Loads {
		raw := l.Raw()
		switch le.Uint32(raw) {
		case lcBuildVersion:
			if len(raw) < 24 || le.Uint32(raw[8:]) != from || changed >= 0 {
				return fmt.Errorf("built for platform %d, not %d", le.Uint32(raw[8:]), from)
			}
			changed = at + 8
		case lcCodeSignature:
			off, size := uint64(le.Uint32(raw[8:])), uint64(le.Uint32(raw[12:]))
			if off+size > uint64(len(b)) {
				return fmt.Errorf("signature out of the file")
			}
			sig = b[off : off+size]
		}
		at += len(raw)
	}
	if changed < 0 || sig == nil {
		return fmt.Errorf("no build version or signature")
	}
	le.PutUint32(b[changed:], to)
	return resign(b, sig, changed, info)
}

// resign puts the hashes of the page at `changed` and of Info.plist into each code
// directory of the signature.
func resign(b, sig []byte, changed int, info []byte) error {
	be := binary.BigEndian
	bad := fmt.Errorf("malformed signature")
	if len(sig) < 12 || be.Uint32(sig) != csSuperBlob {
		return bad
	}
	count, found := int(be.Uint32(sig[8:])), false
	if count > 16 || len(sig) < 12+8*count {
		return bad
	}
	for i := range count {
		off := int(be.Uint32(sig[12+8*i+4:]))
		if off > len(sig)-8 {
			return bad
		}
		cd := sig[off:]
		if be.Uint32(cd) != csCodeDirectory {
			continue // the requirements, or the empty CMS signature of an ad hoc one
		}
		if len(cd) < 44 {
			return bad
		}
		found = true
		hashes, special, code := int(be.Uint32(cd[16:])), int(be.Uint32(cd[24:])), int(be.Uint32(cd[28:]))
		limit, size, page := int(be.Uint32(cd[32:])), int(cd[36]), 1<<cd[39]
		var h hash.Hash
		switch cd[37] {
		case 1:
			h = sha1.New()
		case 2, 3: // 3: cut to 20 bytes
			h = sha256.New()
		default:
			return fmt.Errorf("signature of hash type %d", cd[37])
		}
		n := changed / page
		if limit > len(b) || n >= code || special < csInfoSlot || size > h.Size() ||
			hashes-csInfoSlot*size < 44 || hashes+code*size > len(cd) {
			return bad
		}
		h.Write(b[n*page : min((n+1)*page, limit)])
		copy(cd[hashes+n*size:][:size], h.Sum(nil))
		h.Reset()
		h.Write(info)
		copy(cd[hashes-csInfoSlot*size:][:size], h.Sum(nil))
	}
	if !found {
		return bad
	}
	return nil
}
