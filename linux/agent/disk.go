package main

// The disk: the one file system Linux keeps, ext4 on the host's sparse file (virtio-blk, /dev/vda).
// An empty disk is given the file system the image's template holds. It is mounted at diskMount
// with discards on, so space ext4 frees goes back to the host, and set-user-ID programs working, for
// sudo in environments. Its home directory is /home.

import (
	"bufio"
	"compress/gzip"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"syscall"
)

const (
	diskDevice   = "/dev/vda"
	diskMount    = "/var/lib/desktop"
	diskTemplate = "/usr/lib/desktop/disk.gz"

	// What the template starts with, ahead of the length of the file system it holds and its block
	// size; then runs of blocks, each its first block's number, its count and its bytes, until a
	// count of zero. The build makes it: see ../port.py.
	templateMagic = "DESKEXT4"

	// Where an ext4 superblock's magic number is, and what it is.
	ext4MagicAt = 1024 + 56
	ext4Magic   = 0xef53
)

// diskMounted says whether the disk is mounted, which environments need.
var diskMounted bool

// prepareDisk mounts the disk, giving an empty one its file system first, and mounts its home
// directory on /home. Without a disk, or one that does not mount, /home is memory, which is lost when
// the guest stops.
func prepareDisk() {
	if err := mountDisk(); err != nil {
		logf("the disk: %v; nothing is kept", err)
		if err := syscall.Mount("tmpfs", "/home", "tmpfs", syscall.MS_NOSUID|syscall.MS_NODEV, "mode=0755"); err != nil {
			logf("mounting /home: %v", err)
		}
		return
	}
	diskMounted = true
	home := diskMount + "/home"
	if err := os.MkdirAll(home, 0o755); err != nil {
		logf("making %s: %v", home, err)
	}
	if err := syscall.Mount(home, "/home", "", syscall.MS_BIND, ""); err != nil {
		logf("mounting /home: %v", err)
	}
}

func mountDisk() error {
	if _, err := os.Stat(diskDevice); err != nil {
		return err
	}
	formatted, err := hasFileSystem()
	if err != nil {
		return err
	}
	if !formatted {
		if err := format(); err != nil {
			return fmt.Errorf("making its file system: %w", err)
		}
		logf("the disk was given its file system")
	}
	if err := os.MkdirAll(diskMount, 0o755); err != nil {
		return err
	}
	return syscall.Mount(diskDevice, diskMount, "ext4", syscall.MS_NODEV, "discard")
}

func hasFileSystem() (bool, error) {
	disk, err := os.Open(diskDevice)
	if err != nil {
		return false, err
	}
	defer disk.Close()
	var magic [2]byte
	if _, err := disk.ReadAt(magic[:], ext4MagicAt); err != nil {
		return false, err
	}
	return binary.LittleEndian.Uint16(magic[:]) == ext4Magic, nil
}

// format writes the template's blocks to the disk, which reads as zeroes everywhere else. The block
// holding the superblock goes last, once the rest is on the disk, so a disk the guest stopped
// writing part way is still empty to the next start.
func format() error {
	source, err := os.Open(diskTemplate)
	if err != nil {
		return err
	}
	defer source.Close()
	unpacked, err := gzip.NewReader(source)
	if err != nil {
		return err
	}
	reader := bufio.NewReader(unpacked)

	var header struct {
		Magic     [8]byte
		Length    uint64
		BlockSize uint32
	}
	if err := binary.Read(reader, binary.LittleEndian, &header); err != nil {
		return err
	}
	if string(header.Magic[:]) != templateMagic || header.BlockSize == 0 {
		return errors.New("the template is not one")
	}

	disk, err := os.OpenFile(diskDevice, os.O_RDWR, 0)
	if err != nil {
		return err
	}
	defer disk.Close()
	size, err := disk.Seek(0, io.SeekEnd)
	if err != nil {
		return err
	}
	if uint64(size) < header.Length {
		return fmt.Errorf("it holds %d bytes, and the file system %d", size, header.Length)
	}

	blockSize := int64(header.BlockSize)
	var first []byte
	for {
		var run struct {
			Block uint64
			Count uint32
		}
		if err := binary.Read(reader, binary.LittleEndian, &run); err != nil {
			return err
		}
		if run.Count == 0 {
			break
		}
		if run.Block+uint64(run.Count) > header.Length/uint64(blockSize) {
			return errors.New("the template reaches past its file system")
		}
		bytes := make([]byte, int64(run.Count)*blockSize)
		if _, err := io.ReadFull(reader, bytes); err != nil {
			return err
		}
		at := int64(run.Block) * blockSize
		if run.Block == 0 {
			first, bytes, at = bytes[:blockSize], bytes[blockSize:], blockSize
		}
		if _, err := disk.WriteAt(bytes, at); err != nil {
			return err
		}
	}
	if first == nil {
		return errors.New("the template has no superblock")
	}
	if err := disk.Sync(); err != nil {
		return err
	}
	if _, err := disk.WriteAt(first, 0); err != nil {
		return err
	}
	return disk.Sync()
}
