package main

// The time zone, which is the host's. The worker sends its name and its rules, a TZif file, after every Hello and when
// it changes. An environment with the zone installed has /etc/localtime linked to it, whose target is also where
// programs find the zone's name, and any other has the rules themselves there. Programs read it as they start.

import (
	"bytes"
	"os"
	"path/filepath"
	"sync"
)

const (
	installedZones = "/usr/share/zoneinfo"
	// What /etc/localtime of the image's own userland links to (port.py).
	systemZone = "/run/desktop/localtime"
)

var zone struct {
	sync.Mutex
	name  string
	rules []byte
}

// setZone gives the image's userland and the environments in use the zone. One prepared later takes it then.
func setZone(name string, rules []byte) {
	if !filepath.IsLocal(name) {
		logf("the time zone %q is not a name", name)
		return
	}
	zone.Lock()
	changed := zone.name != name || !bytes.Equal(zone.rules, rules)
	zone.name, zone.rules = name, bytes.Clone(rules)
	zone.Unlock()
	if !changed {
		return
	}
	if err := os.MkdirAll(filepath.Dir(systemZone), 0o755); err != nil {
		logf("setting the time zone: %v", err)
	} else if err := writeZone(systemZone, rules); err != nil {
		logf("setting the time zone: %v", err)
	}

	// Apart, since an environment stays locked while it is installed.
	go func() {
		environments.Lock()
		var known []*environment
		for _, e := range environments.byKey {
			known = append(known, e)
		}
		environments.Unlock()
		for _, e := range known {
			e.lock.Lock()
			if e.prepared {
				e.takeZone()
			}
			e.lock.Unlock()
		}
	}()
}

// writeZone makes a file hold a zone's rules. UTC has none, and is what a program without the file takes.
func writeZone(name string, rules []byte) error {
	if len(rules) == 0 {
		if err := os.Remove(name); err != nil && !os.IsNotExist(err) {
			return err
		}
		return nil
	}
	return replaceFile(name, rules, 0o644)
}

// takeZone gives an environment the zone, where it does not have it. It is called with the environment locked.
func (e *environment) takeZone() {
	zone.Lock()
	name, rules := zone.name, zone.rules
	zone.Unlock()
	if name == "" {
		return
	}
	if err := e.linkZone(name, rules); err != nil {
		logf("setting the time zone in %s: %v", e.reference, err)
	}
}

func (e *environment) linkZone(name string, rules []byte) error {
	root := e.root()
	local, err := insideRoot(root, "/etc/localtime", false)
	if err != nil {
		return err
	}
	installed := filepath.Join(installedZones, name)
	found, err := insideRoot(root, installed, true)
	if err != nil {
		return err
	}
	if information, err := os.Stat(found); err == nil && information.Mode().IsRegular() {
		if target, err := os.Readlink(local); err != nil || target != installed {
			temporary := local + ".desktop-new"
			os.Remove(temporary)
			if err := os.Symlink(installed, temporary); err != nil {
				return err
			}
			if err := os.Rename(temporary, local); err != nil {
				return err
			}
		}
	} else if err := writeZone(local, rules); err != nil {
		return err
	}

	// Debian's name for it, where the environment keeps one.
	named, err := insideRoot(root, "/etc/timezone", true)
	if err != nil {
		return err
	}
	if had, err := os.ReadFile(named); err == nil && string(had) != name+"\n" {
		return replaceFile(named, []byte(name+"\n"), 0o644)
	}
	return nil
}
