package main

// Unpacking an image's layers into a root file system, as a container runtime does: each layer is a tar archive
// applied over the ones before, whose whiteouts (.wh.<name>) remove what lower layers made and whose opaque marker
// (.wh..wh..opq) empties a directory of it. Every path is resolved inside the root, symbolic links included, so an
// archive cannot write outside it, and nothing is removed across a file system boundary.

import (
	"archive/tar"
	"compress/gzip"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

const (
	whiteoutPrefix = ".wh."
	whiteoutOpaque = ".wh..wh..opq"

	// The most symbolic links resolving one path follows, as Linux's own limit.
	mostLinks = 40
)

var errTooManyLinks = errors.New("too many levels of symbolic links")

// insideRoot resolves `name` inside `root` as if root were /: ".." stops at the root, and a symbolic link, absolute
// or relative, is followed within it. The last component is followed only if `followLast`.
func insideRoot(root, name string, followLast bool) (string, error) {
	resolved := ""
	pending := strings.Split(name, "/")
	links := 0
	for len(pending) > 0 {
		part := pending[0]
		pending = pending[1:]
		switch part {
		case "", ".":
			continue
		case "..":
			if resolved = path.Dir(resolved); resolved == "." {
				resolved = ""
			}
			continue
		}
		next := path.Join(resolved, part)
		if len(pending) == 0 && !followLast {
			resolved = next
			break
		}
		information, err := os.Lstat(filepath.Join(root, next))
		if err != nil || information.Mode()&os.ModeSymlink == 0 {
			resolved = next
			continue
		}
		if links++; links > mostLinks {
			return "", errTooManyLinks
		}
		target, err := os.Readlink(filepath.Join(root, next))
		if err != nil {
			return "", err
		}
		if strings.HasPrefix(target, "/") {
			resolved = ""
		}
		pending = append(strings.Split(target, "/"), pending...)
	}
	return filepath.Join(root, resolved), nil
}

// deviceOf is the file system a path is on.
func deviceOf(name string) (uint64, error) {
	information, err := os.Lstat(name)
	if err != nil {
		return 0, err
	}
	return uint64(information.Sys().(*syscall.Stat_t).Dev), nil
}

// removeTree removes `name` and what is beneath it, refusing anything on a file system other than `device`, such
// as a folder mounted there.
func removeTree(name string, device uint64) error {
	information, err := os.Lstat(name)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	if uint64(information.Sys().(*syscall.Stat_t).Dev) != device {
		return fmt.Errorf("%s is on another file system", name)
	}
	if information.IsDir() {
		entries, err := os.ReadDir(name)
		if err != nil {
			return err
		}
		for _, entry := range entries {
			if err := removeTree(filepath.Join(name, entry.Name()), device); err != nil {
				return err
			}
		}
	}
	return os.Remove(name)
}

// unpackLayer applies one layer, gzipped or not, over what `root` holds.
func unpackLayer(root string, layer io.Reader, compressed bool) error {
	device, err := deviceOf(root)
	if err != nil {
		return err
	}
	if compressed {
		unzipped, err := gzip.NewReader(layer)
		if err != nil {
			return err
		}
		defer unzipped.Close()
		layer = unzipped
	}
	archive := tar.NewReader(layer)
	// What this layer has made, which an opaque marker keeps, and the times of its directories, set once their
	// contents are in.
	made := map[string]bool{}
	type stamp struct {
		name     string
		modified time.Time
	}
	var stamps []stamp
	for {
		header, err := archive.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
		name := path.Clean("/" + header.Name)
		directory, base := path.Split(name)
		if name == "/" {
			continue
		}
		parent, err := insideRoot(root, directory, true)
		if err != nil {
			return err
		}

		if base == whiteoutOpaque {
			entries, err := os.ReadDir(parent)
			if err != nil && !errors.Is(err, os.ErrNotExist) {
				return err
			}
			for _, entry := range entries {
				child := filepath.Join(parent, entry.Name())
				if !made[child] {
					if err := removeTree(child, device); err != nil {
						return err
					}
				}
			}
			continue
		}
		if hidden, found := strings.CutPrefix(base, whiteoutPrefix); found {
			if hidden == "" || hidden == "." || hidden == ".." {
				continue
			}
			if err := removeTree(filepath.Join(parent, hidden), device); err != nil {
				return err
			}
			continue
		}

		if err := os.MkdirAll(parent, 0o755); err != nil {
			return err
		}
		target := filepath.Join(parent, base)
		existing, err := os.Lstat(target)
		if err == nil && !(existing.IsDir() && header.Typeflag == tar.TypeDir) {
			if err := removeTree(target, device); err != nil {
				return err
			}
		}
		made[target] = true

		mode := uint32(header.Mode & 0o7777)
		switch header.Typeflag {
		case tar.TypeDir:
			if err := os.Mkdir(target, 0o700); err != nil && !errors.Is(err, os.ErrExist) {
				return err
			}
			stamps = append(stamps, stamp{target, header.ModTime})
		case tar.TypeReg:
			file, err := os.OpenFile(target, os.O_CREATE|os.O_EXCL|os.O_WRONLY|syscall.O_NOFOLLOW, 0o600)
			if err != nil {
				return err
			}
			_, err = io.Copy(file, archive)
			if closed := file.Close(); err == nil {
				err = closed
			}
			if err != nil {
				return err
			}
		case tar.TypeSymlink:
			if err := os.Symlink(header.Linkname, target); err != nil {
				return err
			}
		case tar.TypeLink:
			source, err := insideRoot(root, header.Linkname, false)
			if err != nil {
				return err
			}
			if err := os.Link(source, target); err != nil {
				return err
			}
			continue
		case tar.TypeChar, tar.TypeBlock, tar.TypeFifo:
			kind := map[byte]uint32{tar.TypeChar: syscall.S_IFCHR, tar.TypeBlock: syscall.S_IFBLK,
				tar.TypeFifo: syscall.S_IFIFO}[header.Typeflag]
			device := int((header.Devmajor&0xfff)<<8 | header.Devminor&0xff | (header.Devminor&^0xff)<<12)
			if err := syscall.Mknod(target, kind|0o600, device); err != nil {
				return err
			}
		default:
			delete(made, target)
			continue
		}

		if err := os.Lchown(target, header.Uid, header.Gid); err != nil {
			return err
		}
		if header.Typeflag == tar.TypeSymlink {
			continue
		}
		// After the owner, which clears the set-user-ID and set-group-ID bits.
		if err := syscall.Chmod(target, mode); err != nil {
			return err
		}
		for key, value := range header.PAXRecords {
			if attribute, found := strings.CutPrefix(key, "SCHILY.xattr."); found {
				if err := syscall.Setxattr(target, attribute, []byte(value), 0); err != nil {
					logf("unpacking %s: setting %s: %v", name, attribute, err)
				}
			}
		}
		if header.Typeflag != tar.TypeDir {
			if err := os.Chtimes(target, header.ModTime, header.ModTime); err != nil {
				return err
			}
		}
	}
	for index := len(stamps) - 1; index >= 0; index-- {
		os.Chtimes(stamps[index].name, stamps[index].modified, stamps[index].modified)
	}
	return nil
}
