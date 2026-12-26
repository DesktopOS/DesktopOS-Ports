package main

// The host's commands: this program, run as desktop in any environment, runs one on the host, and is to it what the
// agent is to `linux`. It asks the agent on desktopSocket, which connects it to the host. There, the `linux` that
// allowed the command this one runs under starts it, under the sandbox profile the person named. See
// services/vms.md#desktop-commands-in-linux in DesktopOS.

import (
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

const (
	desktopName    = "desktop"
	desktopProgram = programsDirectory + "/" + desktopName
	desktopSocket  = programsDirectory + "/desktop.socket"

	// Where programs find it.
	desktopLink = "/usr/local/bin/" + desktopName

	// The variable that names the command a program runs under, by the agent's number for it, or 0 for none.
	allowanceName = "DESKTOP_COMMAND"

	// What a program without the variable sends in its place, as one that sudo started has none, and what the variable
	// is for the programs of an application, which no command started.
	allowanceUnknown     = 0xffffffff
	allowanceApplication = 0xfffffffe

	// The exit statuses for a command that does not run, as a shell's, and for a mistake in how it is asked for.
	desktopFailed = 127
	desktopMisuse = 2

	desktopUsage = "usage: desktop COMMAND [ARGUMENT ...]\n" +
		"  run COMMAND on DesktopOS, which this Linux runs in, and exit with its status\n"
	desktopDenied             = "nothing is allowed. Start this Linux command with linux --desktop PROFILE, such as Inspect."
	desktopRefusedApplication = "nothing is allowed. You can change this in Settings > Privacy on DesktopOS."
)

// What the commands that run may have the host run: by the agent's number for each, which it keeps when the Terminal
// it ran in comes back, what the host knows its `linux` by now, or 0 where that allowed nothing.
var allowances = allowanceTable{hosts: map[uint32]allowance{}}

type allowance struct {
	host  uint32
	order uint64
}

type allowanceTable struct {
	sync.Mutex
	hosts map[uint32]allowance
	next  uint32
	order uint64
}

// add gives a command that starts its number.
func (t *allowanceTable) add(host uint32) uint32 {
	t.Lock()
	t.next++
	number := t.next
	t.Unlock()
	t.set(number, host)
	return number
}

func (t *allowanceTable) set(number, host uint32) {
	t.Lock()
	defer t.Unlock()
	t.order++
	t.hosts[number] = allowance{host, t.order}
}

// end forgets a command whose `linux` has gone.
func (t *allowanceTable) end(number uint32) {
	t.Lock()
	defer t.Unlock()
	delete(t.hosts, number)
}

// find gives what the host knows the `linux` of command `number` by, or 0 for none: for allowanceUnknown, the last that
// allowed anything, and for allowanceApplication, what the person allows applications.
func (t *allowanceTable) find(number uint32) uint32 {
	t.Lock()
	defer t.Unlock()
	if number == allowanceApplication {
		return desktopApplication
	}
	if number != allowanceUnknown {
		return t.hosts[number].host
	}
	var last allowance
	for _, each := range t.hosts {
		if each.host != 0 && each.order > last.order {
			last = each
		}
	}
	return last.host
}

func allowanceVariable(number uint32) string {
	return allowanceName + "=" + strconv.FormatUint(uint64(number), 10)
}

// Whether desktopProgram is there for environments to link to.
var desktopServed bool

// serveDesktop puts the agent at desktopProgram, and connects what runs it to the host.
func serveDesktop() {
	err := func() error {
		if err := os.MkdirAll(programsDirectory, 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(desktopProgram, nil, 0o755); err != nil {
			return err
		}
		if err := syscall.Mount(agentProgram, desktopProgram, "", syscall.MS_BIND, ""); err != nil {
			return err
		}
		listener, err := net.Listen("unix", desktopSocket)
		if err != nil {
			return err
		}
		if err := os.Chmod(desktopSocket, 0o666); err != nil {
			return err
		}
		go func() {
			for {
				connection, err := listener.Accept()
				if err != nil {
					logf("accepting a command of the host's: %v", err)
					time.Sleep(time.Second)
					continue
				}
				go passDesktop(connection)
			}
		}()
		return nil
	}()
	if err != nil {
		logf("the host's commands will not run: %v", err)
		return
	}
	desktopServed = true
}

// linkDesktop makes the agent what an environment's programs find as desktop, unless it has one there already.
func linkDesktop(root string) {
	if !desktopServed {
		return
	}
	link, err := insideRoot(root, desktopLink, false)
	if err != nil {
		return
	}
	if err := os.Symlink(desktopProgram, link); err != nil && !os.IsExist(err) {
		logf("linking %s: %v", link, err)
	}
}

// passDesktop connects a program that runs desktop to the host, by what the command it runs under is allowed. The host
// ends its connection once the command has, and hangs up on the command when this one ends.
func passDesktop(program net.Conn) {
	defer program.Close()
	asked, err := readMessage(program)
	body := fields{bytes: asked.payload}
	number := body.u32()
	if err != nil || asked.kind != messageDesktop || body.failed {
		return
	}
	host, err := vsockDial(desktopPort)
	if err != nil {
		writeMessage(program, messageDesktopAnswer, u32Bytes(desktopRefused))
		return
	}
	defer host.Close()
	if err := writeMessage(host, messageDesktop, u32Bytes(allowances.find(number))); err != nil {
		return
	}
	go func() {
		io.Copy(host, program)
		// The host takes no more once the command has ended, while the other copy may still have its last output and
		// status to pass on. What the program sends until it has read them is dropped.
		io.Copy(io.Discard, program)
		// Ends the other copy too, for a program that ended first.
		program.Close()
		host.Close()
	}()
	io.Copy(program, host)
}

// The connection to the host, as desktop has it.
type desktopConnection struct {
	net.Conn
	writing sync.Mutex
}

func (c *desktopConnection) send(kind uint32, payload []byte) error {
	c.writing.Lock()
	defer c.writing.Unlock()
	return writeMessage(c, kind, payload)
}

// commandNumber is what names the command this program runs under.
func commandNumber() uint32 {
	named, there := os.LookupEnv(allowanceName)
	if !there {
		return allowanceUnknown
	}
	// One that is not a number names no command.
	number, _ := strconv.ParseUint(named, 10, 32)
	return uint32(number)
}

// dialDesktop connects to the host through the agent, and gives DesktopAnswer's status.
func dialDesktop() (*desktopConnection, uint32, error) {
	dialed, err := net.Dial("unix", desktopSocket)
	if err != nil {
		return nil, 0, err
	}
	connection := &desktopConnection{Conn: dialed}
	status := uint32(desktopRefused)
	if err = connection.send(messageDesktop, u32Bytes(commandNumber())); err == nil {
		var answer message
		if answer, err = readMessage(connection); err == nil {
			body := fields{bytes: answer.payload}
			status = body.u32()
			if answer.kind != messageDesktopAnswer || body.failed {
				err = errMalformed
			}
		}
	}
	if err != nil || status != desktopReady {
		connection.Close()
		return nil, status, err
	}
	return connection, status, nil
}

// terminalMode reads a terminal's mode, and fails for what is not one.
func terminalMode(fd uintptr) (syscall.Termios, bool) {
	var mode syscall.Termios
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, fd, syscall.TCGETS, uintptr(unsafe.Pointer(&mode)))
	return mode, errno == 0
}

func setTerminalMode(fd uintptr, mode syscall.Termios) {
	syscall.Syscall(syscall.SYS_IOCTL, fd, syscall.TCSETS, uintptr(unsafe.Pointer(&mode)))
}

// raw is `mode` with every key passed on as it is typed, as cfmakeraw makes it but for output: a command of the host's
// ends its lines with a newline alone, which this terminal has to make a return too.
func raw(mode syscall.Termios) syscall.Termios {
	mode.Iflag &^= syscall.IGNBRK | syscall.BRKINT | syscall.PARMRK | syscall.ISTRIP | syscall.INLCR | syscall.IGNCR |
		syscall.ICRNL | syscall.IXON
	mode.Oflag |= syscall.OPOST | syscall.ONLCR
	mode.Lflag &^= syscall.ECHO | syscall.ECHONL | syscall.ICANON | syscall.ISIG | syscall.IEXTEN
	mode.Cflag &^= syscall.CSIZE | syscall.PARENB
	mode.Cflag |= syscall.CS8
	mode.Cc[syscall.VMIN], mode.Cc[syscall.VTIME] = 1, 0
	return mode
}

// terminalSize is the terminal's rows and columns, as Resize has them.
func terminalSize() []byte {
	size := struct{ rows, columns, x, y uint16 }{}
	syscall.Syscall(syscall.SYS_IOCTL, uintptr(syscall.Stdout), syscall.TIOCGWINSZ, uintptr(unsafe.Pointer(&size)))
	return []byte{byte(size.rows), byte(size.rows >> 8), byte(size.columns), byte(size.columns >> 8)}
}

// desktopStart is the Start message's payload for a command.
func desktopStart(arguments []string, terminal bool) []byte {
	flags, size := uint32(0), make([]byte, 4)
	if terminal {
		flags, size = startTerminal, terminalSize()
	}
	texts := func(values []string) []byte {
		listed := u32Bytes(uint32(len(values)))
		for _, value := range values {
			listed = append(listed, textBytes(value)...)
		}
		return listed
	}
	var variables []string
	for _, name := range []string{"TERM", "COLORTERM"} {
		if value, there := os.LookupEnv(name); there && terminal {
			variables = append(variables, name+"="+value)
		}
	}
	directory, err := os.Getwd()
	if err == nil {
		directory, err = filepath.EvalSymlinks(directory)
	}
	if err != nil {
		directory = ""
	}
	start := append(u32Bytes(flags), size...)
	start = append(start, texts(arguments)...)
	start = append(start, texts(variables)...)
	start = append(start, textBytes(directory)...)
	// No environment, Terminal or allowance.
	start = append(start, textBytes("")...)
	start = append(start, textBytes("")...)
	return append(start, u32Bytes(0)...)
}

// runOnDesktop is desktop: it runs a command on the host, and returns the status to exit with.
func runOnDesktop(arguments []string) int {
	fail := func(why string) int {
		fmt.Fprintln(os.Stderr, "desktop: "+why)
		return desktopFailed
	}
	guide := len(arguments) == 0
	if !guide && strings.HasPrefix(arguments[0], "-") {
		switch arguments[0] {
		case "--help", "-h":
			guide, arguments = true, nil
		case "--":
			arguments = arguments[1:]
			guide = len(arguments) == 0
		default:
			fmt.Fprintf(os.Stderr, "desktop: unknown option %s\n%s", arguments[0], desktopUsage)
			return desktopMisuse
		}
	}

	connection, status, err := dialDesktop()
	denied := desktopDenied
	if commandNumber() == allowanceApplication {
		denied = desktopRefusedApplication
	}
	switch {
	case err != nil:
		return fail("DesktopOS did not answer.")
	case status == desktopRefused && guide:
		fmt.Printf("%s\nNow, %s\n", desktopUsage, denied)
		return 0
	case status == desktopRefused:
		return fail(denied)
	case status != desktopReady:
		return fail("too many commands are running.")
	}
	defer connection.Close()

	_, reads := terminalMode(uintptr(syscall.Stdin))
	mode, writes := terminalMode(uintptr(syscall.Stdout))
	terminal := reads && writes
	start := desktopStart(arguments, terminal)
	if len(start) > mostPayload {
		return fail("the command is too long.")
	}
	if err := connection.send(messageStart, start); err != nil {
		return fail("DesktopOS did not answer.")
	}
	restore := func() {}
	if terminal && !guide {
		setTerminalMode(uintptr(syscall.Stdin), raw(mode))
		restore = func() { setTerminalMode(uintptr(syscall.Stdin), mode) }
	}
	defer restore()

	signals := make(chan os.Signal, 4)
	signal.Notify(signals, syscall.SIGWINCH, syscall.SIGINT, syscall.SIGTERM, syscall.SIGHUP)
	go func() {
		for received := range signals {
			if received == syscall.SIGWINCH {
				if terminal {
					connection.send(messageResize, terminalSize())
				}
				continue
			}
			restore()
			os.Exit(128 + int(received.(syscall.Signal)))
		}
	}()
	if !guide {
		go sendInput(connection)
	}
	status, err = receiveOutput(connection)
	if err != nil {
		restore()
		fmt.Fprintln(os.Stderr, "desktop: the connection to DesktopOS ended.")
		return 1
	}
	return int(status)
}

// sendInput sends standard input until its end, and says so.
func sendInput(connection *desktopConnection) {
	buffer := make([]byte, 16<<10)
	for {
		count, err := os.Stdin.Read(buffer)
		if count > 0 && connection.send(messageInput, buffer[:count]) != nil {
			return
		}
		if err != nil {
			connection.send(messageInputEnd, nil)
			return
		}
	}
}

// receiveOutput writes what the command does until it ends, and returns its status, as a shell gives one a signal
// ended.
func receiveOutput(connection *desktopConnection) (uint32, error) {
	for {
		received, err := readMessage(connection)
		if err != nil {
			return 0, err
		}
		body := fields{bytes: received.payload}
		switch received.kind {
		case messageOutput:
			output := os.Stdout
			if body.u32() == 2 {
				output = os.Stderr
			}
			if _, err := output.Write(body.bytes); err != nil && !errors.Is(err, syscall.EAGAIN) {
				return 0, err
			}
		case messageExit:
			kind, value := body.u32(), body.u32()
			if kind == exitSignal {
				return 128 + value, nil
			}
			return value & 0xff, nil
		}
	}
}
