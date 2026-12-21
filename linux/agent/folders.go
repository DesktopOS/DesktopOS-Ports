package main

// The host's folders shared with Linux, at the same paths as on the host: the worker's virtio file
// system, tagged hostTag, mounted at hostMount, with its /Desktop, /User and /Volumes bound over the
// image's empty directories of those names. Above the folders, the host shows only the names that
// lead to them.

import (
	"os"
	"syscall"
)

const (
	hostTag   = "desktop"
	hostMount = "/run/desktop/host"
)

var hostFolders = []string{"/Desktop", "/User", "/Volumes"}

// Whether the shared folders are mounted. Only the control connection's goroutine mounts them.
var foldersMounted bool

// prepareFolders mounts the shared folders. Without them, /Desktop, /User and /Volumes stay empty.
func prepareFolders() {
	if err := os.MkdirAll(hostMount, 0o755); err != nil {
		logf("making %s: %v", hostMount, err)
		return
	}
	// The worker says which files Linux maps into its window rather than copying (dax=inode).
	if err := syscall.Mount(hostTag, hostMount, "virtiofs", syscall.MS_NOSUID|syscall.MS_NODEV, "dax=inode"); err != nil {
		logf("mounting the shared folders: %v", err)
		return
	}
	foldersMounted = true
	for _, folder := range hostFolders {
		if err := syscall.Mount(hostMount+folder, folder, "", syscall.MS_BIND, ""); err != nil {
			logf("mounting %s: %v", folder, err)
		}
	}
}
