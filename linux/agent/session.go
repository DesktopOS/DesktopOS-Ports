package main

import (
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// What a command is given unless the host names it.
func baseEnvironment(user account) []string {
	return []string{
		"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
		"HOME=" + user.home,
		"USER=" + user.name,
		"LOGNAME=" + user.name,
		"SHELL=/bin/sh",
		"LANG=C.UTF-8",
	}
}

// How long output is still read after a command's process ends, for what a process it left
// behind on the terminal writes.
const drainTime = 200 * time.Millisecond

// A connection from the monitor, which runs one command.
type session struct {
	connection *os.File
	writing    sync.Mutex
}

func (s *session) send(kind uint32, payload []byte) error {
	s.writing.Lock()
	defer s.writing.Unlock()
	return writeMessage(s.connection, kind, payload)
}

// fail tells the monitor a command could not start, as a shell would: a message and status 127.
func (s *session) fail(format string, arguments ...any) {
	text := fmt.Sprintf("linux: "+format+"\n", arguments...)
	s.send(messageOutput, append(u32Bytes(2), text...))
	s.send(messageExit, append(u32Bytes(exitCode), u32Bytes(127)...))
}

func serve(connection *os.File) {
	defer connection.Close()
	s := &session{connection: connection}
	first, err := readMessage(connection)
	if err != nil || first.kind != messageStart {
		logf("a connection that did not start a command")
		return
	}
	body := fields{bytes: first.payload}
	flags := body.u32()
	rows, columns := body.u16(), body.u16()
	arguments := body.texts()
	environment := body.texts()
	directory := body.text()
	if body.failed {
		logf("a malformed start")
		return
	}
	s.run(flags&startTerminal != 0, rows, columns, arguments, environment, directory)
}

// lookPath finds a program as a shell does, on the command's PATH.
func lookPath(name string, environment []string) (string, error) {
	if strings.Contains(name, "/") {
		return name, nil
	}
	for _, directory := range filepath.SplitList(value(environment, "PATH")) {
		candidate := filepath.Join(directory, name)
		if information, err := os.Stat(candidate); err == nil && !information.IsDir() &&
			information.Mode()&0o111 != 0 {
			return candidate, nil
		}
	}
	return "", fmt.Errorf("%s: not found", name)
}

func ioctl(fd uintptr, request uintptr, argument unsafe.Pointer) error {
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, fd, request, uintptr(argument)); errno != 0 {
		return errno
	}
	return nil
}

func resize(terminal *os.File, rows, columns uint16) {
	size := struct{ rows, columns, x, y uint16 }{rows, columns, 0, 0}
	ioctl(terminal.Fd(), syscall.TIOCSWINSZ, unsafe.Pointer(&size))
}

// openTerminal makes a pseudoterminal, and returns its two ends.
func openTerminal() (*os.File, *os.File, error) {
	controller, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		return nil, nil, err
	}
	var unlock int32
	var number uint32
	if err = ioctl(controller.Fd(), syscall.TIOCSPTLCK, unsafe.Pointer(&unlock)); err == nil {
		err = ioctl(controller.Fd(), syscall.TIOCGPTN, unsafe.Pointer(&number))
	}
	if err != nil {
		controller.Close()
		return nil, nil, err
	}
	terminal, err := os.OpenFile(fmt.Sprintf("/dev/pts/%d", number), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		controller.Close()
		return nil, nil, err
	}
	return controller, terminal, nil
}

// value returns a variable's value in an environment, the last if it is there more than once.
func value(environment []string, name string) string {
	found := ""
	for _, entry := range environment {
		if value, ok := strings.CutPrefix(entry, name+"="); ok {
			found = value
		}
	}
	return found
}

func (s *session) run(terminal bool, rows, columns uint16, arguments, given []string, directory string) {
	user := waitForUser()
	environment := append(baseEnvironment(user), given...)
	var program string
	var err error
	if len(arguments) == 0 {
		// No command is a login shell, which is named with a leading "-".
		program = value(environment, "SHELL")
		arguments = []string{"-" + filepath.Base(program)}
	} else if program, err = lookPath(arguments[0], environment); err != nil {
		s.fail("%v", err)
		return
	}
	// Host folders are not in the guest yet, so a command whose folder is missing starts at home.
	if information, err := os.Stat(directory); err != nil || !information.IsDir() {
		directory = user.home
	}

	attributes := &syscall.ProcAttr{Dir: directory, Env: environment, Sys: &syscall.SysProcAttr{
		Setsid:     true,
		Credential: &syscall.Credential{Uid: userID, Gid: userID, Groups: []uint32{userID}},
	}}
	var input io.WriteCloser
	var outputs []*os.File
	var mine []*os.File
	var controller *os.File
	if terminal {
		var ending *os.File
		controller, ending, err = openTerminal()
		if err != nil {
			s.fail("making a terminal: %v", err)
			return
		}
		resize(controller, rows, columns)
		attributes.Files = []uintptr{ending.Fd(), ending.Fd(), ending.Fd()}
		attributes.Sys.Setctty = true
		attributes.Sys.Ctty = 0
		input, outputs, mine = controller, []*os.File{controller}, []*os.File{ending}
	} else {
		var ends [3][2]*os.File
		for i := range ends {
			if ends[i][0], ends[i][1], err = os.Pipe(); err != nil {
				s.fail("making pipes: %v", err)
				return
			}
		}
		attributes.Files = []uintptr{ends[0][0].Fd(), ends[1][1].Fd(), ends[2][1].Fd()}
		input, outputs = ends[0][1], []*os.File{ends[1][0], ends[2][0]}
		mine = []*os.File{ends[0][0], ends[1][1], ends[2][1]}
	}

	pid, ended, err := children.start(func() (int, error) {
		return syscall.ForkExec(program, arguments, attributes)
	})
	for _, file := range mine {
		file.Close()
	}
	if err != nil {
		input.Close()
		for _, output := range outputs {
			output.Close()
		}
		s.fail("%s: %v", arguments[0], err)
		return
	}

	// Output, until every writer has closed its end or, after the process ends, it stops coming.
	var reading sync.WaitGroup
	for index, output := range outputs {
		reading.Add(1)
		go func(output *os.File, stream uint32) {
			defer reading.Done()
			buffer := make([]byte, 16<<10)
			for {
				count, err := output.Read(buffer)
				if count > 0 {
					if s.send(messageOutput, append(u32Bytes(stream), buffer[:count]...)) != nil {
						return
					}
				}
				if err != nil {
					return
				}
			}
		}(output, uint32(index+1))
	}

	// Input and resizes from the monitor. The command is hung up on if the connection ends first.
	go func() {
		s.take(input, controller)
		children.hangUp(pid)
	}()

	status := <-ended
	finished := make(chan struct{})
	go func() {
		reading.Wait()
		close(finished)
	}()
	select {
	case <-finished:
	case <-time.After(drainTime):
	}
	for _, output := range outputs {
		output.Close()
	}
	if !terminal {
		input.Close()
	}

	kind, value := uint32(exitCode), uint32(status.ExitStatus())
	if status.Signaled() {
		kind, value = exitSignal, uint32(status.Signal())
	}
	s.send(messageExit, binary.LittleEndian.AppendUint32(u32Bytes(kind), value))
}

// take passes what the monitor sends to the command until the connection ends.
func (s *session) take(input io.WriteCloser, controller *os.File) {
	for {
		received, err := readMessage(s.connection)
		if err != nil {
			return
		}
		body := fields{bytes: received.payload}
		switch received.kind {
		case messageInput:
			if _, err := input.Write(received.payload); err != nil {
				return
			}
		case messageInputEnd:
			if controller == nil {
				input.Close()
			}
		case messageResize:
			rows, columns := body.u16(), body.u16()
			if controller != nil && !body.failed {
				resize(controller, rows, columns)
			}
		}
	}
}
