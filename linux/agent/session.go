package main

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// What a command is given: defaults, then what its environment has, where the GPU's drivers are and what its image
// names, then where the session's sockets are, then the user's, whose own programs are found first, as a login shell
// of Debian's has it, then what the host names.
func commandEnvironment(user account, shell string, has, given []string) []string {
	environment := []string{"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "LANG=C.UTF-8"}
	environment = append(environment, has...)
	if sessionServed {
		environment = append(environment, windowVariables...)
	}
	if links.serving {
		environment = append(environment, "BROWSER="+openerProgram)
	}
	environment = append(environment, "HOME="+user.home, "USER="+user.name, "LOGNAME="+user.name, "SHELL="+shell,
		"PATH="+user.home+"/.local/bin:"+value(environment, "PATH"))
	return append(environment, given...)
}

// How long output is still waited for after a command's process ends, for what a process it left
// behind on the terminal writes, and the most then read of what is there already: as much as a pipe
// is let hold.
const (
	drainTime = 200 * time.Millisecond
	mostLeft  = 1 << 20
)

// A connection from the worker, which runs one command.
type session struct {
	connection *os.File
	writing    sync.Mutex
	terminal   bool
	// The terminal's size, as it is when the command starts.
	rows, columns uint16
	// What the worker sends after Start, until the connection ends.
	incoming chan message
	// Input sent before the command started, which it is given first.
	early []message
}

func (s *session) send(kind uint32, payload []byte) error {
	s.writing.Lock()
	defer s.writing.Unlock()
	return writeMessage(s.connection, kind, payload)
}

// say writes text for the person to standard error. A terminal is in raw mode, so each line ends
// with a carriage return there as well.
func (s *session) say(text string) {
	if s.terminal {
		text = strings.ReplaceAll(text, "\n", "\r\n")
	}
	s.send(messageOutput, append(u32Bytes(2), text...))
}

func (s *session) exit(status uint32) {
	s.send(messageExit, append(u32Bytes(exitCode), u32Bytes(status)...))
}

// fail tells the worker a command could not start, as a shell would: a message and status 127.
func (s *session) fail(format string, arguments ...any) {
	s.say(fmt.Sprintf("linux: "+format+"\n", arguments...))
	s.exit(127)
}

// refuse tells the person why the command was not run, and exits with status 1.
func (s *session) refuse(text string) {
	s.say(text + "\n")
	s.exit(1)
}

// receive reads what the worker sends after Start into incoming, until the connection ends.
func (s *session) receive() {
	defer close(s.incoming)
	for {
		received, err := readMessage(s.connection)
		if err != nil {
			return
		}
		s.incoming <- received
	}
}

func serve(connection *os.File) {
	defer connection.Close()
	s := &session{connection: connection, incoming: make(chan message, 16)}
	first, err := readMessage(connection)
	if err != nil || first.kind != messageStart {
		logf("a connection that did not start a command")
		return
	}
	body := fields{bytes: first.payload}
	flags := body.u32()
	s.rows, s.columns = body.u16(), body.u16()
	arguments := body.texts()
	given := body.texts()
	directory := body.text()
	named := body.text()
	window := body.text()
	allowed := body.u32()
	if body.failed {
		logf("a malformed start")
		return
	}
	s.terminal = flags&startTerminal != 0
	go s.receive()
	// Once the session is done, what the worker still sends is dropped, until the connection ends.
	defer func() {
		go func() {
			for range s.incoming {
			}
		}()
	}()

	user := waitForUser()
	if flags&startApplication != 0 {
		if len(arguments) == 0 {
			s.fail("no application was named")
			return
		}
		for i := range arguments[1:] {
			arguments[i+1] = atHome(arguments[i+1], user)
		}
		s.openApplication(user, arguments[0], arguments[1:])
		return
	}
	if s.terminal && window != "" {
		if c := takeKept(window, named, arguments); c != nil {
			allowances.set(c.number, allowed)
			defer allowances.end(c.number)
			s.reconnect(c)
			return
		}
	}
	var inside *environment
	if named != systemEnvironment {
		found, shown, err := findEnvironment(named)
		if err != nil {
			s.refuse(fmt.Sprintf("%s is not an image name.", named))
			return
		}
		if !s.obtain(found, shown, named, flags&startInstall != 0, user) {
			return
		}
		inside = found
	}
	if flags&(startInstall|startPrepare) != 0 && len(arguments) == 0 {
		s.exit(0)
		return
	}
	number := allowances.add(allowed)
	defer allowances.end(number)
	s.run(inside, user, arguments, append(given, allowanceVariable(number)), directory,
		&command{terminal: window, environment: named, arguments: arguments, number: number})
}

// lookPath finds a program as a shell does, on the command's PATH, in a root.
func lookPath(root, name string, environment []string) (string, error) {
	if strings.Contains(name, "/") {
		return name, nil
	}
	for _, directory := range filepath.SplitList(value(environment, "PATH")) {
		candidate := path.Join(directory, name)
		found, err := insideRoot(root, candidate, true)
		if err != nil {
			continue
		}
		if information, err := os.Stat(found); err == nil && !information.IsDir() &&
			information.Mode()&0o111 != 0 {
			return candidate, nil
		}
	}
	return "", fmt.Errorf("%s: not found", name)
}

// ioctl leaves the file as it is for Go to wait on, which File.Fd does not.
func ioctl(file *os.File, request uintptr, argument unsafe.Pointer) error {
	raw, err := file.SyscallConn()
	if err != nil {
		return err
	}
	var errno syscall.Errno
	if err := raw.Control(func(fd uintptr) {
		_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, fd, request, uintptr(argument))
	}); err != nil {
		return err
	}
	if errno != 0 {
		return errno
	}
	return nil
}

func resize(terminal *os.File, rows, columns uint16) {
	size := struct{ rows, columns, x, y uint16 }{rows, columns, 0, 0}
	ioctl(terminal, syscall.TIOCSWINSZ, unsafe.Pointer(&size))
}

// openTerminal makes a pseudoterminal, and returns its two ends.
func openTerminal() (*os.File, *os.File, error) {
	controller, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		return nil, nil, err
	}
	var unlock int32
	var number uint32
	if err = ioctl(controller, syscall.TIOCSPTLCK, unsafe.Pointer(&unlock)); err == nil {
		err = ioctl(controller, syscall.TIOCGPTN, unsafe.Pointer(&number))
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

// surroundings are the root, the shell and the variables of what runs in an environment, or in the image's own
// userland without one.
func surroundings(inside *environment, user account, given []string) (root, shell string, environment []string) {
	root, shell = "/", "/bin/sh"
	var has []string
	if inside != nil {
		root, shell = inside.root(), inside.shell
		if inside.graphics {
			has = append(has, graphicsVariables()...)
		}
		has = append(has, inside.image.Env...)
	}
	return root, shell, commandEnvironment(user, shell, has, given)
}

// atHome is a path the host names, which begins with ~ in the user's home directory.
func atHome(named string, user account) string {
	if named == "~" || strings.HasPrefix(named, "~/") {
		return user.home + named[1:]
	}
	return named
}

// startIn is the directory a command starts in: home, if its root does not have `directory` or it names none.
func startIn(root, directory string, user account) string {
	directory = atHome(directory, user)
	if !path.IsAbs(directory) {
		return user.home
	}
	found, err := insideRoot(root, directory, true)
	if err != nil {
		return user.home
	}
	if information, err := os.Stat(found); err != nil || !information.IsDir() {
		return user.home
	}
	return directory
}

// run runs a command in an environment, or in the image's own userland without one. `c` is what it is known by, on a
// terminal.
func (s *session) run(inside *environment, user account, arguments, given []string, directory string, c *command) {
	root, shell, environment := surroundings(inside, user, given)
	var program string
	var err error
	if len(arguments) == 0 {
		// No command is a login shell, which is named with a leading "-".
		program = shell
		arguments = []string{"-" + filepath.Base(program)}
	} else if program, err = lookPath(root, arguments[0], environment); err != nil {
		s.fail("%v", err)
		return
	}

	attributes := &syscall.ProcAttr{Dir: startIn(root, directory, user), Env: environment, Sys: &syscall.SysProcAttr{
		Setsid:     true,
		Credential: &syscall.Credential{Uid: userID, Gid: userID, Groups: []uint32{userID}},
	}}
	terminal := s.terminal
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
		resize(controller, s.rows, s.columns)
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

	pid, ended, err := inside.start(program, arguments, attributes)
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

	if terminal {
		c.pid, c.ended, c.controller = pid, ended, controller
		s.attend(c)
		return
	}

	// Output, until every writer has closed its end or, after the process ends, long enough has passed.
	var reading sync.WaitGroup
	for index, output := range outputs {
		reading.Go(func() { s.relay(output, uint32(index+1), nil) })
	}

	// Input from the worker. The command is hung up on if the connection ends first.
	go func() {
		s.take(input, nil)
		children.signal(pid, syscall.SIGHUP)
	}()

	status := <-ended
	for _, output := range outputs {
		output.SetReadDeadline(time.Now().Add(drainTime))
	}
	reading.Wait()
	for _, output := range outputs {
		output.Close()
	}
	input.Close()
	s.finish(status)
}

// finish tells the worker how the command ended.
func (s *session) finish(status syscall.WaitStatus) {
	kind, value := uint32(exitCode), uint32(status.ExitStatus())
	if status.Signaled() {
		kind, value = exitSignal, uint32(status.Signal())
	}
	s.send(messageExit, binary.LittleEndian.AppendUint32(u32Bytes(kind), value))
}

// relay sends what is written to `output` until there is no more or its deadline, and then what is there already:
// nothing a command wrote before it ended is lost, however slowly it is read. `c` is the command whose terminal it is,
// if one's, which keeps what could not be sent.
func (s *session) relay(output *os.File, stream uint32, c *command) {
	buffer := make([]byte, 16<<10)
	pass := func(count int) bool {
		if c != nil {
			c.modes.write(buffer[:count])
		}
		if s.send(messageOutput, append(u32Bytes(stream), buffer[:count]...)) == nil {
			return true
		}
		if c != nil {
			c.unsent = append(c.unsent, buffer[:count]...)
		}
		return false
	}
	for {
		count, err := output.Read(buffer)
		if count > 0 && !pass(count) {
			return
		}
		if errors.Is(err, os.ErrDeadlineExceeded) {
			break
		}
		if err != nil {
			return
		}
	}
	output.SetReadDeadline(time.Time{})
	raw, err := output.SyscallConn()
	if err != nil {
		return
	}
	raw.Read(func(fd uintptr) bool {
		for left := mostLeft; left > 0; {
			count, err := syscall.Read(int(fd), buffer)
			if err == syscall.EINTR {
				continue
			}
			if err != nil || count == 0 || !pass(count) {
				break
			}
			left -= count
		}
		return true
	})
}

// take passes what the worker sends to the command, what it sent before the command started first,
// until the connection ends.
func (s *session) take(input io.WriteCloser, controller *os.File) {
	early := s.early
	s.early = nil
	for _, received := range early {
		if !give(received, input, controller) {
			return
		}
	}
	for received := range s.incoming {
		if !give(received, input, controller) {
			return
		}
	}
}

// give passes one message to the command, and says whether it can take more.
func give(received message, input io.WriteCloser, controller *os.File) bool {
	body := fields{bytes: received.payload}
	switch received.kind {
	case messageInput:
		if _, err := input.Write(received.payload); err != nil {
			return false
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
	return true
}
