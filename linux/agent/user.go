package main

// The user commands run as: named for the host's, with user and group ID 1000, a home directory on
// the disk and the image's shell. The image's /etc is read-only, so its passwd and group files are
// covered by copies in /run that add the user.

import (
	"bufio"
	"fmt"
	"os"
	"strings"
	"sync"
	"syscall"
)

const (
	userID = 1000
	// What the user is named when the host's name is one the image has already, or none.
	fallbackUser = "user"
)

type account struct {
	name, home string
}

var (
	// The user, once the monitor has named it; ready is closed then, and commands wait for it.
	user      account
	ready     = make(chan struct{})
	readyOnce sync.Once
)

// waitForUser returns the user once the monitor has named it, and the disk and the shared folders
// are mounted.
func waitForUser() account {
	<-ready
	waitPrepared()
	return user
}

// setUser makes the user `name`, once: the monitor names it after every Hello, the same each time.
func setUser(name string) {
	readyOnce.Do(func() {
		if name == "" || strings.ContainsAny(name, ":\n/") || taken("/etc/passwd", name) || taken("/etc/group", name) {
			name = fallbackUser
		}
		user = account{name: name, home: "/home/" + name}
		cover("/etc/passwd", fmt.Sprintf("%s:x:%d:%d:%s:%s:/bin/sh\n", name, userID, userID, name, user.home))
		cover("/etc/group", fmt.Sprintf("%s:x:%d:\n", name, userID))
		if err := os.MkdirAll(user.home, 0o700); err != nil {
			logf("making %s: %v", user.home, err)
		} else if err := os.Chown(user.home, userID, userID); err != nil {
			logf("giving %s to %s: %v", user.home, name, err)
		}
		close(ready)
	})
}

// taken says whether a file of /etc names `name` in its first field.
func taken(path, name string) bool {
	file, err := os.Open(path)
	if err != nil {
		return false
	}
	defer file.Close()
	lines := bufio.NewScanner(file)
	for lines.Scan() {
		if first, _, _ := strings.Cut(lines.Text(), ":"); first == name {
			return true
		}
	}
	return false
}

// cover mounts over a file of /etc a copy in /run with `line` added.
func cover(path, line string) {
	original, err := os.ReadFile(path)
	if err != nil {
		logf("reading %s: %v", path, err)
		return
	}
	if len(original) > 0 && original[len(original)-1] != '\n' {
		original = append(original, '\n')
	}
	covered := "/run/desktop" + path
	if err := os.MkdirAll("/run/desktop/etc", 0o755); err != nil {
		logf("making /run/desktop/etc: %v", err)
		return
	}
	if err := os.WriteFile(covered, append(original, line...), 0o644); err != nil {
		logf("writing %s: %v", covered, err)
		return
	}
	if err := syscall.Mount(covered, path, "", syscall.MS_BIND, ""); err != nil {
		logf("mounting %s: %v", path, err)
	}
}
