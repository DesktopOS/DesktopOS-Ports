package main

// Environments: other distributions' userlands, which commands run in instead of the image's own. Each is an image
// pulled from a registry (registry.go) and unpacked (unpack.go) on the disk, at environmentsRoot/<key>/root, with
// what the image says commands run with in installedFile beside it. That file is written last, so an environment
// without it was not finished, and is cleared before it is installed again. Commands run with the environment as
// their root (namespaces.go), as the user, with /proc, /sys, /dev, /tmp, /run, /home, /User and /Volumes mounted in
// it the first time it is used after the guest starts.

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
)

const (
	environmentsRoot = diskMount + "/environments"
	installedFile    = "image.json"

	// The environment commands run in unless they name one, and what a person knows it as.
	defaultEnvironment     = "debian:13"
	defaultEnvironmentName = "Debian 13"
	// The name of the image's own userland.
	systemEnvironment = "system"

	// The most of a command's output setting up an environment keeps for the log.
	mostSetupOutput = 16 << 10
)

// What an installed environment's installedFile holds.
type installedImage struct {
	Reference string   `json:"reference"`
	Digest    string   `json:"digest"`
	Env       []string `json:"env"`
}

// An environment, installed or not. Its lock is held while it is installed and prepared.
type environment struct {
	reference reference
	directory string
	lock      sync.Mutex
	image     *installedImage
	// Whether its file systems are mounted and its user is made, since the guest started, and whether the GPU's
	// drivers are among them.
	prepared bool
	graphics bool
	shell    string
	// Its mount namespace, while it is prepared.
	namespace int
}

var environments = struct {
	sync.Mutex
	byKey map[string]*environment
}{byKey: map[string]*environment{}}

// findEnvironment returns the environment an image's name, or "" for the default, names, and what a person knows
// it as.
func findEnvironment(name string) (*environment, string, error) {
	shown := name
	if name == "" || name == defaultEnvironment {
		name, shown = defaultEnvironment, defaultEnvironmentName
	}
	parsed, err := parseReference(name)
	if err != nil {
		return nil, shown, err
	}
	environments.Lock()
	defer environments.Unlock()
	key := parsed.key()
	found := environments.byKey[key]
	if found == nil {
		found = &environment{reference: parsed, directory: filepath.Join(environmentsRoot, key)}
		environments.byKey[key] = found
	}
	return found, shown, nil
}

func (e *environment) root() string {
	return filepath.Join(e.directory, "root")
}

// installed says whether the environment is installed, reading what it was installed with.
func (e *environment) installed() bool {
	if e.image != nil {
		return true
	}
	data, err := os.ReadFile(filepath.Join(e.directory, installedFile))
	if err != nil {
		return false
	}
	var image installedImage
	if json.Unmarshal(data, &image) != nil {
		return false
	}
	e.image = &image
	return true
}

// What installing tells the person: how much of the image has arrived, then that it is being set up, and what did
// not work but did not stop it.
type installProgress interface {
	downloaded(done, total int64)
	settingUp()
	warn(text string)
}

// A pull of an environment's image, once its manifest is found.
type pull struct {
	registry *registry
	manifest manifest
}

// resolve finds the image's manifest for this guest.
func (e *environment) resolve(ctx context.Context) (*pull, error) {
	from := newRegistry(ctx, e.reference)
	found, err := from.resolve()
	if err != nil {
		return nil, err
	}
	return &pull{from, found}, nil
}

// install downloads and unpacks the image, sets it up for the user, and marks it installed. What it leaves when it
// fails is cleared.
func (e *environment) install(ctx context.Context, p *pull, user account, progress installProgress) error {
	if err := e.clear(); err != nil {
		return err
	}
	image, err := e.unpack(p, progress)
	if err == nil {
		progress.settingUp()
		err = e.setUp(user)
	}
	if err == nil {
		err = e.prepare(user)
	}
	if err == nil {
		if err := e.installSudo(ctx); err != nil {
			logf("installing sudo in %s: %v", e.reference, err)
			if ctx.Err() != nil {
				return ctx.Err()
			}
			progress.warn("Could not install sudo.")
		}
		err = e.markInstalled(image)
	}
	if err != nil {
		if cleared := e.clear(); cleared != nil {
			logf("clearing %s: %v", e.directory, cleared)
		}
		return err
	}
	return nil
}

// unpack downloads the image's layers and unpacks them, and returns what it says commands run with.
func (e *environment) unpack(p *pull, progress installProgress) (installedImage, error) {
	root := e.root()
	image := installedImage{Reference: e.reference.String(), Digest: p.manifest.digest}
	if err := os.MkdirAll(root, 0o755); err != nil {
		return image, err
	}
	configuration, err := p.registry.configuration(p.manifest)
	if err != nil {
		return image, err
	}
	image.Env = configuration.Config.Env
	total, done := p.manifest.size(), p.manifest.Config.Size
	progress.downloaded(done, total)
	for _, layer := range p.manifest.Layers {
		compressed, err := layerCompression(layer.MediaType)
		if err != nil {
			return image, err
		}
		body, err := p.registry.blob(layer, func(count int64) {
			done += count
			progress.downloaded(done, total)
		})
		if err != nil {
			return image, err
		}
		err = unpackLayer(root, body, compressed)
		if closed := body.Close(); err == nil {
			err = closed
		}
		if err != nil {
			return image, err
		}
	}
	return image, nil
}

// The files and directories an environment is given: its host name, what names the guest's own addresses, the
// resolver the agent serves, and where the host's folders are.
var environmentFiles = map[string]string{
	"/etc/hostname":    "linux\n",
	"/etc/hosts":       "127.0.0.1\tlocalhost\n::1\tlocalhost ip6-localhost ip6-loopback\n127.0.1.1\tlinux\n",
	"/etc/resolv.conf": "nameserver 127.0.0.53\n",
}

// setUp gives the environment what the guest gives its own userland, and the user's home what the environment's
// /etc/skel holds that it does not have yet.
func (e *environment) setUp(user account) error {
	root := e.root()
	for name, contents := range environmentFiles {
		target, err := insideRoot(root, name, false)
		if err != nil {
			return err
		}
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		if information, err := os.Lstat(target); err == nil && !information.Mode().IsRegular() {
			if err := os.Remove(target); err != nil {
				return err
			}
		}
		if err := os.WriteFile(target, []byte(contents), 0o644); err != nil {
			return err
		}
	}
	for _, mount := range environmentMounts {
		target, err := insideRoot(root, mount.target, true)
		if err != nil {
			return err
		}
		if err := os.MkdirAll(target, 0o755); err != nil {
			return err
		}
	}
	if link, err := insideRoot(root, "/Home", false); err == nil {
		if _, err := os.Lstat(link); errors.Is(err, os.ErrNotExist) {
			os.Symlink("User/Home", link)
		}
	}
	if skel, err := insideRoot(root, "/etc/skel", true); err == nil {
		if err := copyMissing(skel, user.home); err != nil {
			logf("copying %s to %s: %v", skel, user.home, err)
		}
	}
	return nil
}

// copyMissing copies what `from` holds to `to`, owned by the user, leaving what `to` has already.
func copyMissing(from, to string) error {
	entries, err := os.ReadDir(from)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	for _, entry := range entries {
		source, target := filepath.Join(from, entry.Name()), filepath.Join(to, entry.Name())
		information, err := os.Lstat(source)
		if err != nil {
			return err
		}
		if _, err := os.Lstat(target); err == nil && !information.IsDir() {
			continue
		}
		switch {
		case information.IsDir():
			if err := os.Mkdir(target, information.Mode().Perm()); err != nil && !errors.Is(err, os.ErrExist) {
				return err
			}
			os.Lchown(target, userID, userID)
			if err := copyMissing(source, target); err != nil {
				return err
			}
		case information.Mode()&os.ModeSymlink != 0:
			destination, err := os.Readlink(source)
			if err != nil {
				return err
			}
			if err := os.Symlink(destination, target); err != nil {
				return err
			}
			os.Lchown(target, userID, userID)
		case information.Mode().IsRegular():
			data, err := os.ReadFile(source)
			if err != nil {
				return err
			}
			if err := os.WriteFile(target, data, information.Mode().Perm()); err != nil {
				return err
			}
			os.Lchown(target, userID, userID)
		}
	}
	return nil
}

// markInstalled writes installedFile, once what it describes is on the disk.
func (e *environment) markInstalled(image installedImage) error {
	data, err := json.MarshalIndent(image, "", "  ")
	if err != nil {
		return err
	}
	syscall.Sync()
	temporary := filepath.Join(e.directory, installedFile+".new")
	if err := os.WriteFile(temporary, append(data, '\n'), 0o644); err != nil {
		return err
	}
	if err := os.Rename(temporary, filepath.Join(e.directory, installedFile)); err != nil {
		return err
	}
	syscall.Sync()
	e.image = &image
	poke(applications.changed)
	return nil
}

// What an environment has mounted in it, in order.
var environmentMounts = []struct {
	target, source, kind, options string
	flags                         uintptr
}{
	{"/proc", "proc", "proc", "", syscall.MS_NOSUID | syscall.MS_NODEV | syscall.MS_NOEXEC},
	{"/sys", "/sys", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/dev", "/dev", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/tmp", "tmpfs", "tmpfs", "mode=1777", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/run", "tmpfs", "tmpfs", "mode=0755", syscall.MS_NOSUID | syscall.MS_NODEV},
	{deviceRecords, deviceRecords, "", "", syscall.MS_BIND},
	{runtimeDirectory, runtimeDirectory, "", "", syscall.MS_BIND},
	{displaysDirectory, displaysDirectory, "", "", syscall.MS_BIND},
	{linksDirectory, linksDirectory, "", "", syscall.MS_BIND | syscall.MS_REC},
	{programsDirectory, programsDirectory, "", "", syscall.MS_BIND | syscall.MS_REC},
	{hostMount, hostMount, "", "", syscall.MS_BIND},
	{"/home", "/home", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/Desktop", "/Desktop", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/User", "/User", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/Volumes", "/Volumes", "", "", syscall.MS_BIND | syscall.MS_REC},
}

// prepare mounts the environment's file systems and makes its user, once after the guest starts. What it mounted
// is unmounted if it fails.
func (e *environment) prepare(user account) error {
	if e.prepared {
		return nil
	}
	root := e.root()
	err := func() error {
		for _, mount := range environmentMounts {
			target, err := insideRoot(root, mount.target, true)
			if err != nil {
				return err
			}
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
			options := mount.options
			if mount.kind == "tmpfs" {
				options = sized(options)
			}
			if err := syscall.Mount(mount.source, target, mount.kind, mount.flags, options); err != nil {
				return fmt.Errorf("mounting %s: %w", mount.target, err)
			}
		}
		e.graphics = e.mountGraphics()
		linkOpener(root)
		linkElevator(root)
		linkDesktop(root)
		e.takeZone()
		e.giveFonts()
		if err := e.makeUser(user); err != nil {
			return err
		}
		return e.separate()
	}()
	if err != nil {
		if unmounted := unmountBeneath(root); unmounted != nil {
			logf("unmounting %s: %v", root, unmounted)
		}
		return err
	}
	e.prepared = true
	return nil
}

// makeUser gives the environment the user: in its passwd, group and shadow files, in place of any user or group
// with the same name or ID, with bash as its shell where the environment has it, and allowed to run anything with
// sudo without a password.
func (e *environment) makeUser(user account) error {
	root := e.root()
	e.shell = "/bin/sh"
	if bash, err := insideRoot(root, "/bin/bash", true); err == nil {
		if information, err := os.Stat(bash); err == nil && information.Mode().IsRegular() {
			e.shell = "/bin/bash"
		}
	}
	id := strconv.Itoa(userID)
	removed := map[string]bool{user.name: true}
	replace := func(name, line string, drop func(fields []string) bool) error {
		file, err := insideRoot(root, name, false)
		if err != nil {
			return err
		}
		return rewriteLines(file, line, func(fields []string) bool {
			if drop(fields) {
				removed[fields[0]] = true
				return true
			}
			return false
		})
	}
	byNameOrID := func(fields []string) bool {
		return removed[fields[0]] || (len(fields) > 2 && fields[2] == id)
	}
	byName := func(fields []string) bool { return removed[fields[0]] }
	if err := replace("/etc/passwd", fmt.Sprintf("%s:x:%d:%d:%s:%s:%s", user.name, userID, userID, user.name,
		user.home, e.shell), byNameOrID); err != nil {
		return err
	}
	if err := replace("/etc/shadow", user.name+":*::0:99999:7:::", byName); err != nil {
		return err
	}
	if err := replace("/etc/group", fmt.Sprintf("%s:x:%d:", user.name, userID), byNameOrID); err != nil {
		return err
	}
	if err := replace("/etc/gshadow", user.name+":!::", byName); err != nil {
		return err
	}
	sudoers, err := insideRoot(root, "/etc/sudoers.d", true)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(sudoers, 0o750); err != nil {
		return err
	}
	return replaceFile(filepath.Join(sudoers, "desktop"), []byte(user.name+" ALL=(ALL:ALL) NOPASSWD: ALL\n"), 0o440)
}

// rewriteLines rewrites a file of /etc whose fields are separated by colons, without the lines `drop` picks and
// with `line` added. A file the environment does not have is left without one.
func rewriteLines(name, line string, drop func(fields []string) bool) error {
	original, err := os.ReadFile(name)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	var kept bytes.Buffer
	lines := bufio.NewScanner(bytes.NewReader(original))
	for lines.Scan() {
		text := lines.Text()
		if text != "" && !strings.HasPrefix(text, "#") && drop(strings.Split(text, ":")) {
			continue
		}
		kept.WriteString(text + "\n")
	}
	kept.WriteString(line + "\n")
	information, err := os.Stat(name)
	if err != nil {
		return err
	}
	if err := replaceFile(name, kept.Bytes(), information.Mode().Perm()); err != nil {
		return err
	}
	status := information.Sys().(*syscall.Stat_t)
	return os.Chown(name, int(status.Uid), int(status.Gid))
}

// replaceFile replaces a file whole, by writing a new one and renaming it over.
func replaceFile(name string, data []byte, mode os.FileMode) error {
	temporary := name + ".desktop-new"
	if err := os.WriteFile(temporary, data, mode); err != nil {
		return err
	}
	if err := os.Chmod(temporary, mode); err != nil {
		return err
	}
	return os.Rename(temporary, name)
}

// How each kind of distribution installs sudo, by its package manager: the first whose program the environment
// has.
var sudoInstalls = []struct {
	program  string
	commands [][]string
}{
	{"/usr/bin/apt-get", [][]string{{"apt-get", "update"}, {"apt-get", "install", "-y", "--no-install-recommends", "sudo"}}},
	{"/usr/bin/dnf", [][]string{{"dnf", "install", "-y", "sudo"}}},
	{"/sbin/apk", [][]string{{"apk", "add", "sudo"}}},
	{"/usr/bin/zypper", [][]string{{"zypper", "--non-interactive", "install", "sudo"}}},
	{"/usr/bin/pacman", [][]string{{"pacman", "-Sy", "--noconfirm", "sudo"}}},
}

// installSudo installs sudo with the environment's package manager, unless it has it already.
func (e *environment) installSudo(ctx context.Context) error {
	root := e.root()
	has := func(program string) bool {
		found, err := insideRoot(root, program, true)
		if err != nil {
			return false
		}
		information, err := os.Stat(found)
		return err == nil && information.Mode().IsRegular()
	}
	if has("/usr/bin/sudo") {
		return nil
	}
	for _, install := range sudoInstalls {
		if !has(install.program) {
			continue
		}
		for _, command := range install.commands {
			program := filepath.Join(filepath.Dir(install.program), command[0])
			if err := e.runAsRoot(ctx, program, command); err != nil {
				return err
			}
		}
		return nil
	}
	return errors.New("no package manager it knows")
}

// runAsRoot runs a program as root in the environment, with no input, and fails with what it wrote if it fails.
func (e *environment) runAsRoot(ctx context.Context, program string, arguments []string) error {
	reading, writing, err := os.Pipe()
	if err != nil {
		return err
	}
	defer reading.Close()
	null, err := os.Open(os.DevNull)
	if err != nil {
		writing.Close()
		return err
	}
	defer null.Close()
	attributes := &syscall.ProcAttr{
		Dir: "/",
		Env: []string{"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root",
			"LANG=C.UTF-8", "DEBIAN_FRONTEND=noninteractive"},
		Files: []uintptr{null.Fd(), writing.Fd(), writing.Fd()},
		Sys:   &syscall.SysProcAttr{Setsid: true},
	}
	pid, ended, err := e.start(program, arguments, attributes)
	writing.Close()
	if err != nil {
		return err
	}
	output := make(chan []byte, 1)
	go func() {
		kept, _ := io.ReadAll(io.LimitReader(reading, mostSetupOutput))
		io.Copy(io.Discard, reading)
		output <- kept
	}()
	var status syscall.WaitStatus
	select {
	case status = <-ended:
	case <-ctx.Done():
		children.signal(pid, syscall.SIGKILL)
		<-ended
		return ctx.Err()
	}
	written := <-output
	if status.Exited() && status.ExitStatus() == 0 {
		return nil
	}
	return fmt.Errorf("%s ended with %v: %s", strings.Join(arguments, " "), status.ExitStatus(),
		strings.TrimSpace(string(written)))
}

// clear unmounts what is mounted in the environment, then removes it. Nothing is removed while anything stays
// mounted, and nothing on another file system, so a folder mounted in it is never removed through it.
func (e *environment) clear() error {
	e.prepared = false
	e.image = nil
	e.unseparate()
	if _, err := os.Lstat(e.directory); errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err := unmountBeneath(e.directory); err != nil {
		return err
	}
	device, err := deviceOf(diskMount)
	if err != nil {
		return err
	}
	return removeTree(e.directory, device)
}

// unmountBeneath unmounts every mount at or below a directory, and fails if any stays.
func unmountBeneath(directory string) error {
	for attempt := 0; attempt < 3; attempt++ {
		mounted, err := mountsBeneath(directory)
		if err != nil {
			return err
		}
		if len(mounted) == 0 {
			return nil
		}
		// The deepest first.
		sort.Slice(mounted, func(i, j int) bool { return len(mounted[i]) > len(mounted[j]) })
		for _, point := range mounted {
			if err := syscall.Unmount(point, syscall.MNT_DETACH); err != nil && err != syscall.EINVAL {
				logf("unmounting %s: %v", point, err)
			}
		}
	}
	if mounted, err := mountsBeneath(directory); err != nil || len(mounted) > 0 {
		return fmt.Errorf("%s still has file systems mounted in it", directory)
	}
	return nil
}

// mountsBeneath lists the mount points at or below a directory.
func mountsBeneath(directory string) ([]string, error) {
	file, err := os.Open("/proc/self/mountinfo")
	if err != nil {
		return nil, err
	}
	defer file.Close()
	var found []string
	lines := bufio.NewScanner(file)
	for lines.Scan() {
		fields := strings.Fields(lines.Text())
		if len(fields) < 5 {
			continue
		}
		point := unescapeMount(fields[4])
		if point == directory || strings.HasPrefix(point, directory+"/") {
			found = append(found, point)
		}
	}
	return found, lines.Err()
}

// unescapeMount reads the octal escapes /proc/self/mountinfo writes for spaces, tabs, newlines and backslashes.
func unescapeMount(text string) string {
	var out strings.Builder
	for index := 0; index < len(text); index++ {
		if text[index] == '\\' && index+3 < len(text) {
			if value, err := strconv.ParseUint(text[index+1:index+4], 8, 8); err == nil {
				out.WriteByte(byte(value))
				index += 3
				continue
			}
		}
		out.WriteByte(text[index])
	}
	return out.String()
}
