package main

// The host's folders a person shared with Linux, at the same paths as on the host: the monitor's
// virtio file system, tagged hostTag, mounted at hostMount, with its /User and /Volumes bound over
// the image's empty directories of those names. Above the folders, the host shows only the names
// that lead to them.

import (
	"bufio"
	"os"
	"slices"
	"sort"
	"strings"
	"syscall"
)

const (
	hostTag   = "desktop"
	hostMount = "/run/desktop/host"
)

var hostFolders = []string{"/User", "/Volumes"}

// Whether the shared folders are mounted. Only the control connection's goroutine mounts and
// unmounts them.
var foldersMounted bool

// prepareFolders mounts the shared folders. Without them, /User and /Volumes stay empty.
func prepareFolders() {
	if err := os.MkdirAll(hostMount, 0o755); err != nil {
		logf("making %s: %v", hostMount, err)
		return
	}
	// The monitor says which files Linux maps into its window rather than copying (dax=inode).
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

// unmountFolders unmounts the shared folders wherever they are mounted, environments' roots among
// them, which a guest being saved does: the monitor then holds nothing of them. It says whether it
// could: not while a process uses one, and then they are mounted again.
func unmountFolders() bool {
	if !foldersMounted {
		return true
	}
	points, err := sharedMounts()
	if err != nil {
		logf("listing the shared folders' mounts: %v", err)
		return false
	}
	for _, point := range points {
		if err := syscall.Unmount(point, 0); err != nil && err != syscall.EINVAL {
			logf("unmounting %s: %v", point, err)
			remountFolders()
			return false
		}
	}
	foldersMounted = false
	return true
}

// remountFolders mounts the shared folders again after unmountFolders failed part way. An
// environment binds them again as a command next starts in it.
func remountFolders() {
	mounted, err := sharedMounts()
	if err != nil {
		return
	}
	if !slices.Contains(mounted, hostMount) {
		prepareFolders()
		return
	}
	for _, folder := range hostFolders {
		if !slices.Contains(mounted, folder) {
			if err := syscall.Mount(hostMount+folder, folder, "", syscall.MS_BIND, ""); err != nil {
				logf("mounting %s: %v", folder, err)
			}
		}
	}
}

// sharedMounts lists the mount points of the shared folders' file system, the deepest first.
func sharedMounts() ([]string, error) {
	file, err := os.Open("/proc/self/mountinfo")
	if err != nil {
		return nil, err
	}
	defer file.Close()
	var found []string
	lines := bufio.NewScanner(file)
	for lines.Scan() {
		// The mount point is the fifth field, and the file system's type follows the separator.
		fields := strings.Fields(lines.Text())
		separator := slices.Index(fields, "-")
		if len(fields) < 5 || separator < 0 || separator+1 >= len(fields) || fields[separator+1] != "virtiofs" {
			continue
		}
		found = append(found, unescapeMount(fields[4]))
	}
	sort.Slice(found, func(i, j int) bool { return len(found[i]) > len(found[j]) })
	return found, lines.Err()
}
