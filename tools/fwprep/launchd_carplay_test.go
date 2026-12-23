// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"os"
	"path/filepath"
	"reflect"
	"testing"
)

func TestCarPlayJobs(t *testing.T) {
	const kit = "com.apple.carkitd"
	const accessory = "com.apple.caraccessoryd"
	const other = "com.apple.dockaccessoryd" // only the package requests this one
	const prefix = "/System/Library/LaunchDaemons/"
	for _, tc := range []struct {
		name, product, machine string
		phone                  bool
	}{
		{"default phone", "iPhone OS", "", true},
		{"explicit phone", "iPhone OS", "iPhone14,7", true},
		{"iPad", "iPhone OS", "iPad14,1", false},
		{"watch", "Watch OS", "", false},
		{"Mac", "macOS", "", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			root := t.TempDir()
			put := func(rel string, data map[string]any) string {
				t.Helper()
				path := filepath.Join(root, rel)
				if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
					t.Fatal(err)
				}
				if err := writePlist(path, data); err != nil {
					t.Fatal(err)
				}
				return path
			}
			put("System/Library/CoreServices/SystemVersion.plist", map[string]any{"ProductName": tc.product})
			if tc.machine != "" {
				dir := filepath.Join(root, "System/Library/Caches/idroid")
				if err := os.MkdirAll(dir, 0o755); err != nil {
					t.Fatal(err)
				}
				if err := os.WriteFile(filepath.Join(dir, identityFile), []byte("machine="+tc.machine+"\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			}
			if carPlayPhone(root) != tc.phone {
				t.Fatal("wrong CarPlay device policy")
			}
			if isMac(root) {
				return // jobCmd takes the Mac-only branch before iOS job processing.
			}

			native := map[string]any{"Label": "com.apple.lsd"}
			jobs := map[string]any{prefix + "com.apple.lsd.plist": native}
			for _, label := range []string{kit, accessory, other} {
				jobs[prefix+label+".plist"] = map[string]any{
					"Label": label, "MachServices": map[string]any{label + ".service": true},
					"RunAtLoad": true, "KeepAlive": true, "LaunchEvents": map[string]any{"example": true},
				}
			}
			cache := put("System/Library/xpc/launchd.plist", map[string]any{"LaunchDaemons": jobs})
			disabled := put("private/var/db/com.apple.xpc.launchd/disabled.plist",
				map[string]any{kit: true, accessory: true, "org.example.preserved": true})
			orig, err := os.ReadFile(cache)
			if err != nil {
				t.Fatal(err)
			}
			put("private/var/jb/Library/idroid/IOKitServices/example.plist", map[string]any{
				"IOClass": "org_example_driver", "Socket": "/var/jb/tmp/example.sock", "LaunchDaemons": []any{other},
			})

			boot := func(carPlay, packages bool) {
				t.Helper()
				args := []string{"-root", root}
				if carPlay {
					args = append(args, "-carplay")
				}
				if packages {
					args = append(args, "-packages")
				}
				if err := jobCmd(args); err != nil {
					t.Fatalf("%v: %v", args, err)
				}
				if data, err := os.ReadFile(cache + ".orig"); err != nil || !bytes.Equal(data, orig) {
					t.Fatalf("changed firmware source: %v", err)
				}
				live := readDict(t, cache)["LaunchDaemons"].(map[string]any)
				overrides := readDict(t, disabled)
				if overrides["org.example.preserved"] != true || !reflect.DeepEqual(live[prefix+"com.apple.lsd.plist"], native) {
					t.Fatal("unrelated override or job changed")
				}
				for label, enabled := range map[string]bool{
					kit: carPlay && tc.phone, accessory: carPlay && tc.phone, other: packages && !isWatch(root),
				} {
					job, present := live[prefix+label+".plist"]
					_, overridden := overrides[label]
					if present != enabled || overridden == enabled || (!enabled && overrides[label] != true) {
						t.Fatalf("%v: %s present=%t disabled=%v", args, label, present, overrides[label])
					}
					want := map[string]any{"Label": label, "MachServices": map[string]any{label + ".service": true}}
					if enabled && !reflect.DeepEqual(job, want) {
						t.Fatalf("%s is not on demand: %#v", label, job)
					}
				}
			}
			if tc.name == "explicit phone" {
				boot(true, false) // a fresh root with CarPlay from the first boot
			}
			boot(false, false) // an existing, pruned root
			bootTwice := func(packages bool) {
				t.Helper()
				boot(true, packages)
				before, err := os.Stat(cache)
				if err != nil {
					t.Fatal(err)
				}
				boot(true, packages)
				if after, err := os.Stat(cache); err != nil || !os.SameFile(before, after) {
					t.Fatal("a second identical boot rewrote the job cache")
				}
			}
			bootTwice(false)
			if tc.phone {
				// A prior snapshot kept the labels but also left eager startup keys.
				doc := readDict(t, cache)
				doc["LaunchDaemons"].(map[string]any)[prefix+kit+".plist"] = jobs[prefix+kit+".plist"]
				if err := writePlist(cache, doc); err != nil {
					t.Fatal(err)
				}
				boot(true, false)
			}
			boot(true, true)
			const shadow = "org.example.shadow.plist"
			if tc.phone {
				// With CarPlay off a package can occupy the pruned label.
				put(filepath.Join("private", packageJobDir, shadow), map[string]any{
					"Label": kit, "Program": "/var/jb/usr/bin/example",
					"MachServices": map[string]any{"org.example.shadow": true},
				})
			}
			boot(false, true)
			if tc.phone {
				if readDict(t, cache)["LaunchDaemons"].(map[string]any)[packageJobKey+shadow] == nil {
					t.Fatal("package did not occupy the pruned label")
				}
				bootTwice(true) // boot checks the firmware key and its original MachServices
				if readDict(t, cache)["LaunchDaemons"].(map[string]any)[packageJobKey+shadow] != nil {
					t.Fatal("package still shadows the restored firmware job")
				}
			}
			boot(true, false)
			boot(false, false)
		})
	}
}

func TestCarPlayMissingOriginal(t *testing.T) {
	// Never promote a previously pruned cache when the firmware source is absent.
	root := t.TempDir()
	xpc := filepath.Join(root, "System/Library/xpc")
	if err := os.MkdirAll(xpc, 0o755); err != nil {
		t.Fatal(err)
	}
	cache := filepath.Join(xpc, "launchd.plist")
	if err := writePlist(cache, map[string]any{"LaunchDaemons": map[string]any{
		"native": map[string]any{"Label": "com.apple.lsd"},
	}}); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(xpc, ".launchd.pruned"), []byte(launchdPruneStamp(root)), 0o644); err != nil {
		t.Fatal(err)
	}
	before, err := os.ReadFile(cache)
	if err != nil {
		t.Fatal(err)
	}
	if err := jobCmd([]string{"-root", root, "-carplay"}); err == nil {
		t.Fatal("enabled CarPlay from a pruned cache without its original")
	}
	if _, err := os.Stat(cache + ".orig"); !os.IsNotExist(err) {
		t.Fatal("created a replacement firmware source")
	}
	if after, err := os.ReadFile(cache); err != nil || !bytes.Equal(before, after) {
		t.Fatal("changed the live cache after a source error")
	}
}
