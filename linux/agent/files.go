package main

// Linux's files on the host. DesktopOS's Machines service serves the user's home directory to the
// host as a volume, and asks for what is in it on a connection the monitor makes to filesPort. Each
// request names a path in the home directory, or a handle an Open or a Make gave, and is answered
// with Answer as its work ends, in any order. A few threads do the work, each locked for its life
// with the user's file-system user and group IDs, so the host can do there what the user can and
// what it makes is the user's. See DesktopOS's services/machines/agent.md#files.

import (
	"encoding/binary"
	"os"
	"runtime"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

const (
	// How many requests are worked on at once.
	fileThreads = 4

	// The most bytes a Read is answered with: an Answer's own fields come first.
	mostRead = mostPayload - 12

	// Answer's flags: more answers to the same request follow.
	answerMore = 1

	// Open's flags.
	openWrite = 1

	// Remove's flags: the name is a directory's, or a file's whose handle is kept.
	removeDirectory = 1
	removeKeep      = 2

	// Rename's flags.
	renameReplace = 1

	// Change's: what it changes.
	changeLength = 1
	changeTime   = 2
	changeMode   = 4

	// Flags the syscall package does not name on every architecture: open's for a descriptor that
	// only names a file, and that of the calls that take a directory and a name for not following a
	// link.
	openPath          = 0x200000
	atSymlinkNoFollow = 0x100

	// openat2's resolve flags, renameat2's flag, and unlinkat's.
	resolveNoSymlinks = 0x04
	resolveBeneath    = 0x08
	renameNoReplace   = 1
	removeDirectoryAt = 0x200

	// utimensat's time that leaves a time as it is.
	timeOmit = 1<<30 - 2

	// What a watched directory is watched for: names coming and going, and what they name being
	// written or changed.
	watchedEvents = syscall.IN_CREATE | syscall.IN_DELETE | syscall.IN_MOVED_FROM | syscall.IN_MOVED_TO |
		syscall.IN_CLOSE_WRITE | syscall.IN_ATTRIB | syscall.IN_DELETE_SELF | syscall.IN_MOVE_SELF |
		syscall.IN_ONLYDIR | syscall.IN_DONT_FOLLOW | syscall.IN_EXCL_UNLINK
)

// struct open_how.
type openHow struct {
	flags, mode, resolve uint64
}

// A file a handle names, closed once nothing uses it and it is closed.
type handle struct {
	descriptor int
	uses       int
	closed     bool
}

// A directory watched for the host, and the Watch requests waiting for it to change: `changed`
// when it did with none waiting, which the next is answered for at once.
type watched struct {
	path    string
	waiting []uint32
	changed bool
}

type fileServer struct {
	connection *os.File
	writing    sync.Mutex

	// The user's home directory, opened to find paths in, and its path and file system.
	home     int
	homePath string
	device   uint64

	lock    sync.Mutex
	handles map[uint32]*handle
	next    uint32

	// Watched directories, by watch descriptor and by path; the inotify instance is made at the first
	// Watch.
	watching sync.Mutex
	inotify  *os.File
	watches  map[int32]*watched
	paths    map[string]int32
}

// serveFiles answers the host's requests on a connection until it ends.
func serveFiles(connection *os.File) {
	defer connection.Close()
	account := waitForUser()
	home, err := syscall.Open(account.home, openPath|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		logf("opening %s for the host: %v", account.home, err)
		return
	}
	var status syscall.Stat_t
	if err := syscall.Fstat(home, &status); err != nil {
		syscall.Close(home)
		logf("opening %s for the host: %v", account.home, err)
		return
	}
	s := &fileServer{
		connection: connection,
		home:       home,
		homePath:   account.home,
		device:     status.Dev,
		handles:    map[uint32]*handle{},
		watches:    map[int32]*watched{},
		paths:      map[string]int32{},
	}
	requests := make(chan message)
	var workers sync.WaitGroup
	for range fileThreads {
		workers.Add(1)
		go func() {
			defer workers.Done()
			s.work(requests)
		}()
	}
	for {
		received, err := readMessage(connection)
		if err != nil {
			break
		}
		requests <- received
	}
	close(requests)
	workers.Wait()
	s.close()
}

// work answers requests on a thread of its own with the user's file-system identity. The thread is
// never unlocked, so it ends with the goroutine rather than running other work with that identity.
func (s *fileServer) work(requests <-chan message) {
	runtime.LockOSThread()
	failed := becomeUser()
	if failed != nil {
		logf("taking the user's identity for the host's requests: %v", failed)
	}
	for request := range requests {
		body := fields{bytes: request.payload}
		id := body.u32()
		if body.failed {
			continue
		}
		if failed != nil {
			s.answer(id, syscall.EACCES, 0, nil)
			continue
		}
		s.handle(id, request.kind, &body)
	}
}

// becomeUser gives this thread alone the user's file-system user and group IDs and groups: the
// system calls themselves, since the syscall package's change every thread.
func becomeUser() error {
	groups := [1]uint32{userID}
	if _, _, errno := syscall.RawSyscall(syscall.SYS_SETGROUPS, 1, uintptr(unsafe.Pointer(&groups[0])), 0); errno != 0 {
		return errno
	}
	syscall.RawSyscall(syscall.SYS_SETFSGID, userID, 0, 0)
	syscall.RawSyscall(syscall.SYS_SETFSUID, userID, 0, 0)
	// Each answers with the ID it had, which an ID that is not one leaves.
	group, _, _ := syscall.RawSyscall(syscall.SYS_SETFSGID, ^uintptr(0), 0, 0)
	user, _, _ := syscall.RawSyscall(syscall.SYS_SETFSUID, ^uintptr(0), 0, 0)
	if group != userID || user != userID {
		return syscall.EPERM
	}
	return nil
}

func (s *fileServer) handle(id, kind uint32, body *fields) {
	var answer []byte
	var err error
	switch kind {
	case messageList:
		path := body.text()
		if !body.failed {
			s.list(id, path)
			return
		}
	case messageOpen:
		flags := body.u32()
		path := body.text()
		if !body.failed {
			answer, err = s.openFile(flags, path)
		}
	case messageRead:
		which := body.u32()
		offset := body.u64()
		length := body.u32()
		if !body.failed {
			answer, err = s.read(which, int64(offset), length)
		}
	case messageWrite:
		which := body.u32()
		offset := body.u64()
		if !body.failed {
			err = s.write(which, int64(offset), body.bytes)
		}
	case messageClose:
		which := body.u32()
		if !body.failed {
			s.release(which, true)
		}
	case messageSync:
		which := body.u32()
		if !body.failed {
			err = s.with(which, syscall.Fsync)
		}
	case messageMake:
		fileType := body.u32()
		mode := body.u32()
		path := body.text()
		target := body.text()
		if !body.failed {
			answer, err = s.make(fileType, mode&0o7777, path, target)
		}
	case messageRemove:
		flags := body.u32()
		path := body.text()
		if !body.failed {
			answer, err = s.remove(flags, path)
		}
	case messageRename:
		flags := body.u32()
		from := body.text()
		to := body.text()
		if !body.failed {
			answer, err = s.rename(flags, from, to)
		}
	case messageChange:
		which := body.u32()
		length := body.u64()
		modified := body.i64()
		mode := body.u32()
		kept := body.u32()
		path := body.text()
		if !body.failed {
			answer, err = s.change(which, int64(length), modified, mode&0o7777, kept, path)
		}
	case messageSpace:
		answer, err = s.space()
	case messageReadLink:
		path := body.text()
		if !body.failed {
			answer, err = s.readLink(path)
		}
	case messageWatch:
		path := body.text()
		if !body.failed {
			if err = s.watch(id, path); err == nil {
				return
			}
		}
	case messageUnwatch:
		path := body.text()
		if !body.failed {
			s.unwatch(path)
		}
	default:
		err = syscall.ENOSYS
	}
	if body.failed {
		err = syscall.EINVAL
	}
	s.answer(id, err, 0, answer)
}

// answer answers request `id` with `payload`, or with why it failed.
func (s *fileServer) answer(id uint32, err error, flags uint32, payload []byte) {
	code := uint32(0)
	if err != nil {
		code = uint32(syscall.EIO)
		if errno, ok := err.(syscall.Errno); ok {
			code = uint32(errno)
		}
		payload = nil
	}
	body := make([]byte, 0, 12+len(payload))
	body = binary.LittleEndian.AppendUint32(body, id)
	body = binary.LittleEndian.AppendUint32(body, code)
	body = binary.LittleEndian.AppendUint32(body, flags)
	body = append(body, payload...)
	s.writing.Lock()
	defer s.writing.Unlock()
	writeMessage(s.connection, messageAnswer, body)
}

// open opens `path` in the home directory, through no link and not out of it.
func (s *fileServer) open(path string, flags int, mode uint32) (int, error) {
	if path == "" {
		path = "."
	}
	name, err := syscall.BytePtrFromString(path)
	if err != nil {
		return -1, err
	}
	how := openHow{flags: uint64(flags | syscall.O_CLOEXEC), mode: uint64(mode), resolve: resolveBeneath | resolveNoSymlinks}
	for {
		fd, _, errno := syscall.Syscall6(systemCallOpenat2, uintptr(s.home), uintptr(unsafe.Pointer(name)),
			uintptr(unsafe.Pointer(&how)), unsafe.Sizeof(how), 0, 0)
		if errno == syscall.EINTR {
			continue
		}
		if errno != 0 {
			return -1, errno
		}
		return int(fd), nil
	}
}

// parent opens the directory `path` is in, and gives the name it has there. The home directory
// itself, whose path is empty, has none here.
func (s *fileServer) parent(path string) (int, string, error) {
	directory, name := "", path
	if slash := strings.LastIndexByte(path, '/'); slash >= 0 {
		directory, name = path[:slash], path[slash+1:]
	}
	if name == "" || name == "." || name == ".." {
		return -1, "", syscall.EINVAL
	}
	fd, err := s.open(directory, openPath|syscall.O_DIRECTORY, 0)
	return fd, name, err
}

func fstatat(directory int, name string, status *syscall.Stat_t, flags int) error {
	path, err := syscall.BytePtrFromString(name)
	if err != nil {
		return err
	}
	_, _, errno := syscall.Syscall6(systemCallFstatat, uintptr(directory), uintptr(unsafe.Pointer(path)),
		uintptr(unsafe.Pointer(status)), uintptr(flags), 0, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

// atCall makes a system call that takes a directory and a name in it, and other numbers.
func atCall(number uintptr, directory int, name string, a, b, c uintptr) error {
	path, err := syscall.BytePtrFromString(name)
	if err != nil {
		return err
	}
	_, _, errno := syscall.Syscall6(number, uintptr(directory), uintptr(unsafe.Pointer(path)), a, b, c, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

// shown says whether the host is shown a name of this type: a file, a directory or a link.
func shown(mode uint32) bool {
	kind := mode & syscall.S_IFMT
	return kind == syscall.S_IFREG || kind == syscall.S_IFDIR || kind == syscall.S_IFLNK
}

// entry appends what the host is told of a file: its inode, mode, length and modification time.
// Files on another file system than the home directory's are told apart by their device.
func (s *fileServer) entry(into []byte, status *syscall.Stat_t) []byte {
	inode := status.Ino
	if status.Dev != s.device {
		inode = (inode ^ status.Dev<<40) | 1<<63
	}
	into = binary.LittleEndian.AppendUint64(into, inode)
	into = binary.LittleEndian.AppendUint32(into, status.Mode)
	into = binary.LittleEndian.AppendUint64(into, uint64(status.Size))
	return binary.LittleEndian.AppendUint64(into, uint64(status.Mtim.Sec))
}

func appendText(into []byte, text string) []byte {
	into = binary.LittleEndian.AppendUint32(into, uint32(len(text)))
	return append(into, text...)
}

// list answers with what a directory holds, as many answers as it takes.
func (s *fileServer) list(id uint32, path string) {
	directory, err := s.open(path, syscall.O_RDONLY|syscall.O_DIRECTORY, 0)
	if err != nil {
		s.answer(id, err, 0, nil)
		return
	}
	defer syscall.Close(directory)
	payload := make([]byte, 4, mostPayload)
	count := uint32(0)
	buffer := make([]byte, 32<<10)
	var names []string
	for {
		read, err := syscall.ReadDirent(directory, buffer)
		if err == syscall.EINTR {
			continue
		}
		if err != nil {
			s.answer(id, err, 0, nil)
			return
		}
		if read == 0 {
			break
		}
		_, _, names = syscall.ParseDirent(buffer[:read], -1, names[:0])
		for _, name := range names {
			var status syscall.Stat_t
			if fstatat(directory, name, &status, atSymlinkNoFollow) != nil || !shown(status.Mode) {
				continue
			}
			described := appendText(s.entry(nil, &status), name)
			if len(payload)+len(described) > mostPayload-12 {
				binary.LittleEndian.PutUint32(payload, count)
				s.answer(id, nil, answerMore, payload)
				payload, count = payload[:4], 0
			}
			payload = append(payload, described...)
			count++
		}
	}
	binary.LittleEndian.PutUint32(payload, count)
	s.answer(id, nil, 0, payload)
}

// keep gives an open file a handle.
func (s *fileServer) keep(descriptor int) uint32 {
	s.lock.Lock()
	defer s.lock.Unlock()
	for {
		s.next++
		if s.next != 0 && s.handles[s.next] == nil {
			break
		}
	}
	s.handles[s.next] = &handle{descriptor: descriptor}
	return s.next
}

// use gives the file a handle names, held until release; and release lets go of it, closing the
// handle too when `closing`.
func (s *fileServer) use(which uint32) (int, bool) {
	s.lock.Lock()
	defer s.lock.Unlock()
	kept, found := s.handles[which]
	if !found || kept.closed {
		return -1, false
	}
	kept.uses++
	return kept.descriptor, true
}

func (s *fileServer) release(which uint32, closing bool) {
	s.lock.Lock()
	defer s.lock.Unlock()
	kept, found := s.handles[which]
	if !found {
		return
	}
	if closing {
		kept.closed = true
	} else {
		kept.uses--
	}
	if kept.closed && kept.uses == 0 {
		syscall.Close(kept.descriptor)
		delete(s.handles, which)
	}
}

// with calls `call` with the file a handle names.
func (s *fileServer) with(which uint32, call func(int) error) error {
	descriptor, found := s.use(which)
	if !found {
		return syscall.EBADF
	}
	defer s.release(which, false)
	return call(descriptor)
}

// openKept opens a regular file to read, and to write where `write` and the user may. Not a FIFO's
// writer, which would wait.
func openKept(directory int, name string, write bool) (int, error) {
	flags := syscall.O_RDONLY
	if write {
		flags = syscall.O_RDWR
	}
	fd, err := syscall.Openat(directory, name, flags|syscall.O_NOFOLLOW|syscall.O_NONBLOCK|syscall.O_CLOEXEC, 0)
	if err != nil {
		return -1, err
	}
	var status syscall.Stat_t
	if err := syscall.Fstat(fd, &status); err != nil || status.Mode&syscall.S_IFMT != syscall.S_IFREG {
		syscall.Close(fd)
		return -1, syscall.EINVAL
	}
	return fd, nil
}

func (s *fileServer) openFile(flags uint32, path string) ([]byte, error) {
	directory, name, err := s.parent(path)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(directory)
	fd, err := openKept(directory, name, flags&openWrite != 0)
	if err != nil {
		return nil, err
	}
	var status syscall.Stat_t
	syscall.Fstat(fd, &status)
	answer := binary.LittleEndian.AppendUint32(nil, s.keep(fd))
	return s.entry(answer, &status), nil
}

func (s *fileServer) read(which uint32, offset int64, length uint32) ([]byte, error) {
	if length > mostRead {
		length = mostRead
	}
	buffer := make([]byte, length)
	done := 0
	err := s.with(which, func(descriptor int) error {
		for done < len(buffer) {
			read, err := syscall.Pread(descriptor, buffer[done:], offset+int64(done))
			if err == syscall.EINTR {
				continue
			}
			if err != nil {
				return err
			}
			if read == 0 {
				break
			}
			done += read
		}
		return nil
	})
	return buffer[:done], err
}

func (s *fileServer) write(which uint32, offset int64, bytes []byte) error {
	return s.with(which, func(descriptor int) error {
		for done := 0; done < len(bytes); {
			written, err := syscall.Pwrite(descriptor, bytes[done:], offset+int64(done))
			if err == syscall.EINTR {
				continue
			}
			if err != nil {
				return err
			}
			if written == 0 {
				return syscall.EIO
			}
			done += written
		}
		return nil
	})
}

// make makes a file, a directory or a link, and answers with what it made, and a handle to write a
// file with.
func (s *fileServer) make(fileType, mode uint32, path, target string) ([]byte, error) {
	directory, name, err := s.parent(path)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(directory)
	var status syscall.Stat_t
	kept := uint32(0)
	switch fileType {
	case syscall.S_IFREG:
		fd, err := syscall.Openat(directory, name, syscall.O_CREAT|syscall.O_EXCL|syscall.O_RDWR|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, mode)
		if err != nil {
			return nil, err
		}
		// The mode is as asked, whatever the umask took from it.
		syscall.Fchmod(fd, mode)
		syscall.Fstat(fd, &status)
		kept = s.keep(fd)
	case syscall.S_IFDIR:
		if err := syscall.Mkdirat(directory, name, mode); err != nil {
			return nil, err
		}
		syscall.Fchmodat(directory, name, mode, 0)
		err = fstatat(directory, name, &status, atSymlinkNoFollow)
	case syscall.S_IFLNK:
		destination, err := syscall.BytePtrFromString(target)
		if err != nil {
			return nil, err
		}
		link, err := syscall.BytePtrFromString(name)
		if err != nil {
			return nil, err
		}
		_, _, errno := syscall.Syscall(syscall.SYS_SYMLINKAT, uintptr(unsafe.Pointer(destination)), uintptr(directory),
			uintptr(unsafe.Pointer(link)))
		if errno != 0 {
			return nil, errno
		}
		err = fstatat(directory, name, &status, atSymlinkNoFollow)
	default:
		return nil, syscall.EINVAL
	}
	if err != nil {
		return nil, err
	}
	answer := s.entry(nil, &status)
	return binary.LittleEndian.AppendUint32(answer, kept), nil
}

// remove removes a name. With removeKeep the file is opened first, and its handle answered with, so
// the host can go on using what it held.
func (s *fileServer) remove(flags uint32, path string) ([]byte, error) {
	directory, name, err := s.parent(path)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(directory)
	if flags&removeDirectory != 0 {
		return nil, atCall(syscall.SYS_UNLINKAT, directory, name, removeDirectoryAt, 0, 0)
	}
	kept := uint32(0)
	if flags&removeKeep != 0 {
		fd, err := openKept(directory, name, true)
		if err == syscall.EACCES {
			fd, err = openKept(directory, name, false)
		}
		if err != nil {
			return nil, err
		}
		kept = s.keep(fd)
	}
	if err := atCall(syscall.SYS_UNLINKAT, directory, name, 0, 0, 0); err != nil {
		s.release(kept, true)
		return nil, err
	}
	return binary.LittleEndian.AppendUint32(nil, kept), nil
}

// rename renames, and answers with a handle to the file it replaced, if it was one, so the host can
// go on using what it held.
func (s *fileServer) rename(flags uint32, from, to string) ([]byte, error) {
	fromDirectory, fromName, err := s.parent(from)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(fromDirectory)
	toDirectory, toName, err := s.parent(to)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(toDirectory)
	kept := uint32(0)
	how := uintptr(renameNoReplace)
	if flags&renameReplace != 0 {
		how = 0
		fd, err := openKept(toDirectory, toName, true)
		if err == syscall.EACCES {
			fd, err = openKept(toDirectory, toName, false)
		}
		if err == nil {
			kept = s.keep(fd)
		}
	}
	source, err := syscall.BytePtrFromString(fromName)
	if err != nil {
		return nil, err
	}
	destination, err := syscall.BytePtrFromString(toName)
	if err != nil {
		return nil, err
	}
	_, _, errno := syscall.Syscall6(systemCallRenameat2, uintptr(fromDirectory), uintptr(unsafe.Pointer(source)),
		uintptr(toDirectory), uintptr(unsafe.Pointer(destination)), how, 0)
	if errno != 0 {
		s.release(kept, true)
		return nil, errno
	}
	return binary.LittleEndian.AppendUint32(nil, kept), nil
}

// change sets a file's length, modification time or mode, through its handle or at its path, and
// answers with what it is then.
func (s *fileServer) change(which uint32, length, modified int64, mode, kept uint32, path string) ([]byte, error) {
	times := [2]syscall.Timespec{{Nsec: timeOmit}, {Sec: modified}}
	var status syscall.Stat_t
	if kept != 0 {
		err := s.with(kept, func(descriptor int) error {
			if which&changeLength != 0 {
				if err := syscall.Ftruncate(descriptor, length); err != nil {
					return err
				}
			}
			if which&changeTime != 0 {
				_, _, errno := syscall.Syscall6(syscall.SYS_UTIMENSAT, uintptr(descriptor), 0,
					uintptr(unsafe.Pointer(&times[0])), 0, 0, 0)
				if errno != 0 {
					return errno
				}
			}
			if which&changeMode != 0 {
				if err := syscall.Fchmod(descriptor, mode); err != nil {
					return err
				}
			}
			return syscall.Fstat(descriptor, &status)
		})
		if err != nil {
			return nil, err
		}
		return s.entry(nil, &status), nil
	}

	directory, name, err := s.parent(path)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(directory)
	if which&changeLength != 0 {
		fd, err := openKept(directory, name, true)
		if err != nil {
			return nil, err
		}
		err = syscall.Ftruncate(fd, length)
		syscall.Close(fd)
		if err != nil {
			return nil, err
		}
	}
	if which&changeTime != 0 {
		if err := atCall(syscall.SYS_UTIMENSAT, directory, name, uintptr(unsafe.Pointer(&times[0])),
			atSymlinkNoFollow, 0); err != nil {
			return nil, err
		}
	}
	if which&changeMode != 0 {
		if err := syscall.Fchmodat(directory, name, mode, 0); err != nil {
			return nil, err
		}
	}
	if err := fstatat(directory, name, &status, atSymlinkNoFollow); err != nil {
		return nil, err
	}
	return s.entry(nil, &status), nil
}

// space answers with the home directory's file system's block size, blocks and blocks free to the
// user.
func (s *fileServer) space() ([]byte, error) {
	var status syscall.Statfs_t
	if err := syscall.Fstatfs(s.home, &status); err != nil {
		return nil, err
	}
	size := uint64(status.Frsize)
	if size == 0 {
		size = uint64(status.Bsize)
	}
	answer := binary.LittleEndian.AppendUint64(nil, size)
	answer = binary.LittleEndian.AppendUint64(answer, status.Blocks)
	return binary.LittleEndian.AppendUint64(answer, status.Bavail), nil
}

func (s *fileServer) readLink(path string) ([]byte, error) {
	directory, name, err := s.parent(path)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(directory)
	buffer := make([]byte, syscall.PathMax)
	pointer, err := syscall.BytePtrFromString(name)
	if err != nil {
		return nil, err
	}
	read, _, errno := syscall.Syscall6(syscall.SYS_READLINKAT, uintptr(directory), uintptr(unsafe.Pointer(pointer)),
		uintptr(unsafe.Pointer(&buffer[0])), uintptr(len(buffer)), 0, 0)
	if errno != 0 {
		return nil, errno
	}
	return appendText(nil, string(buffer[:read])), nil
}

// watch answers `id` once the directory at `path` changes, at once if it has since it was last
// answered for. The watch lasts until Unwatch, or the connection's end.
func (s *fileServer) watch(id uint32, path string) error {
	s.watching.Lock()
	defer s.watching.Unlock()
	if s.inotify == nil {
		fd, err := syscall.InotifyInit1(syscall.IN_CLOEXEC | syscall.IN_NONBLOCK)
		if err != nil {
			return err
		}
		s.inotify = os.NewFile(uintptr(fd), "inotify")
		go s.changes(s.inotify)
	}
	absolute := s.homePath
	if path != "" {
		absolute += "/" + path
	}
	descriptor, err := syscall.InotifyAddWatch(int(s.inotify.Fd()), absolute, watchedEvents)
	if err != nil {
		return err
	}
	wd := int32(descriptor)
	state := s.watches[wd]
	if state == nil {
		state = &watched{path: path}
		s.watches[wd] = state
		s.paths[path] = wd
	}
	if state.changed {
		state.changed = false
		s.answer(id, nil, 0, nil)
		return nil
	}
	state.waiting = append(state.waiting, id)
	return nil
}

// unwatch ends the watch on a directory, answering what waits on it as canceled.
func (s *fileServer) unwatch(path string) {
	s.watching.Lock()
	defer s.watching.Unlock()
	wd, found := s.paths[path]
	if !found {
		return
	}
	state := s.watches[wd]
	delete(s.paths, path)
	delete(s.watches, wd)
	for _, id := range state.waiting {
		s.answer(id, syscall.ECANCELED, 0, nil)
	}
	syscall.InotifyRmWatch(int(s.inotify.Fd()), uint32(wd))
}

// changes reads inotify's events until it is closed, and answers what waits on each directory they
// are in.
func (s *fileServer) changes(inotify *os.File) {
	buffer := make([]byte, 16<<10)
	for {
		read, err := inotify.Read(buffer)
		if err != nil {
			return
		}
		s.watching.Lock()
		for at := 0; at+16 <= read; {
			wd := int32(binary.LittleEndian.Uint32(buffer[at:]))
			mask := binary.LittleEndian.Uint32(buffer[at+4:])
			length := int(binary.LittleEndian.Uint32(buffer[at+12:]))
			at += 16 + length
			if mask&syscall.IN_Q_OVERFLOW != 0 {
				for _, state := range s.watches {
					s.changed(state)
				}
				continue
			}
			state := s.watches[wd]
			if state == nil {
				continue
			}
			s.changed(state)
			// The directory has gone, and its watch with it.
			if mask&syscall.IN_IGNORED != 0 {
				delete(s.watches, wd)
				if s.paths[state.path] == wd {
					delete(s.paths, state.path)
				}
			}
		}
		s.watching.Unlock()
	}
}

// changed answers what waits for a directory to change, or notes for the next Watch that it did.
// Under s.watching.
func (s *fileServer) changed(state *watched) {
	if len(state.waiting) == 0 {
		state.changed = true
		return
	}
	for _, id := range state.waiting {
		s.answer(id, nil, 0, nil)
	}
	state.waiting = nil
}

// close closes every handle and the watches once the connection has ended.
func (s *fileServer) close() {
	s.lock.Lock()
	for which, kept := range s.handles {
		syscall.Close(kept.descriptor)
		delete(s.handles, which)
	}
	s.lock.Unlock()
	s.watching.Lock()
	if s.inotify != nil {
		s.inotify.Close()
	}
	s.watching.Unlock()
	syscall.Close(s.home)
}
