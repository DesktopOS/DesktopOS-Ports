package main

// Commands on a terminal that outlive their connection. When the guest is saved as the computer stops, the Terminal a
// command ran in is gone and comes back as the computer starts, with the same ID (services/restore.md in DesktopOS).
// The command keeps its terminal in Linux meanwhile, and the same command given in the same Terminal is connected to it
// again. A connection that ends otherwise is a hang-up.

import (
	"bytes"
	"fmt"
	"math"
	"os"
	"slices"
	"strconv"
	"sync"
	"syscall"
	"time"
)

const (
	// How long after its connection ended a command may yet be kept, as the guest's saving is only then said: a
	// Terminal is told that the computer stops a little before the guest is saved.
	savingDelay = 2 * time.Second

	// How many commands are kept. The oldest is hung up on past it.
	mostKept = 16

	// How long a kept command's terminal has another size for as it is connected again, for its program to notice.
	resizeTime = 100 * time.Millisecond
)

// saving counts how often the worker has said that the guest is to be saved and commands keep their terminals. `told`
// is closed each time.
var saving = struct {
	sync.Mutex
	count uint64
	told  chan struct{}
}{told: make(chan struct{})}

func savingTold() {
	saving.Lock()
	defer saving.Unlock()
	saving.count++
	close(saving.told)
	saving.told = make(chan struct{})
}

func savingCount() uint64 {
	saving.Lock()
	defer saving.Unlock()
	return saving.count
}

// savedSince says whether the guest is to be saved, or was, since savingCount gave `count`, waiting for it a while.
func savedSince(count uint64) bool {
	late := time.After(savingDelay)
	for {
		saving.Lock()
		now, told := saving.count, saving.told
		saving.Unlock()
		if now != count {
			return true
		}
		select {
		case <-told:
		case <-late:
			return false
		}
	}
}

// A command on a terminal of its own.
type command struct {
	pid        int
	ended      chan syscall.WaitStatus
	controller *os.File

	// What it is known by to be connected again: the Terminal's ID, the environment and what was asked for.
	terminal, environment string
	arguments             []string

	// What its programs' commands of the host's are known by (desktop.go).
	number uint32

	// What was read from its terminal and could not be sent, and what it has made of the terminal.
	unsent []byte
	modes  terminalModes
}

// hangUp tells the command that its terminal is gone.
func (c *command) hangUp() {
	children.signal(c.pid, syscall.SIGHUP)
}

// The commands that wait to be connected again, the oldest first.
var kept struct {
	sync.Mutex
	commands []*command
}

func keep(c *command) {
	kept.Lock()
	defer kept.Unlock()
	kept.commands = append(kept.commands, c)
	if len(kept.commands) > mostKept {
		oldest := kept.commands[0]
		kept.commands = slices.Delete(kept.commands, 0, 1)
		oldest.hangUp()
		oldest.controller.Close()
	}
}

// takeKept gives the command kept for a Terminal that asks for the same, which is kept no more, or nil.
func takeKept(terminal, environment string, arguments []string) *command {
	kept.Lock()
	defer kept.Unlock()
	for index, c := range kept.commands {
		if c.terminal == terminal && c.environment == environment && slices.Equal(c.arguments, arguments) {
			kept.commands = slices.Delete(kept.commands, index, index+1)
			return c
		}
	}
	return nil
}

// reconnect puts a kept command's terminal as it left it and has its program draw again, and goes on with it.
func (s *session) reconnect(c *command) {
	if modes := c.modes.setting(); len(modes) > 0 {
		s.send(messageOutput, append(u32Bytes(1), modes...))
	}
	if left := c.unsent; len(left) > 0 {
		c.unsent = nil
		s.send(messageOutput, append(u32Bytes(1), left...))
	}
	// A program hears of a size only when it is another.
	resize(c.controller, max(s.rows, 2)-1, s.columns)
	time.Sleep(resizeTime)
	resize(c.controller, s.rows, s.columns)
	s.attend(c)
}

// attend carries a terminal's bytes between its command and the worker until the command ends, and says how. If the
// connection ends first, the command is kept where the guest is being saved, and is otherwise hung up on.
func (s *session) attend(c *command) {
	saves := savingCount()
	c.controller.SetReadDeadline(time.Time{})
	relayed := make(chan struct{})
	go func() {
		defer close(relayed)
		s.relay(c.controller, 1, c)
	}()
	lost := make(chan struct{})
	go func() {
		defer close(lost)
		s.take(c.controller, c.controller)
	}()

	var status syscall.WaitStatus
	select {
	case status = <-c.ended:
	case <-lost:
		if c.terminal != "" && savedSince(saves) {
			c.controller.SetReadDeadline(time.Now())
			<-relayed
			keep(c)
			return
		}
		c.hangUp()
		status = <-c.ended
	}
	c.controller.SetReadDeadline(time.Now().Add(drainTime))
	<-relayed
	c.controller.Close()
	s.finish(status)
}

// The private modes (DECSET) that a program on a terminal sets and resets, which another terminal in its place is to
// be told of: the alternate screen, mouse reports, bracketed paste, a hidden cursor and the like.
type terminalModes struct {
	set map[int]bool
	// How much of ESC [ ? has been read, then the digits and semicolons.
	at         int
	parameters []byte
}

var (
	modeStart = []byte("\x1b[?")

	// The alternate screen's, which come before what is drawn on it.
	screenModes = []int{1049, 1047, 47}

	// Set in a terminal no program has changed: wrapping at its edge, and the cursor.
	usualModes = []int{7, 25}

	// Synchronized output, which a program sets for one picture.
	synchronizedMode = 2026
)

// The longest list of modes read, which is more than programs set at once.
const mostParameters = 64

// write reads what the program writes, in any pieces.
func (m *terminalModes) write(written []byte) {
	for len(written) > 0 {
		if m.at == 0 {
			start := bytes.IndexByte(written, modeStart[0])
			if start < 0 {
				return
			}
			written = written[start:]
		}
		next := written[0]
		written = written[1:]
		switch {
		case m.at < len(modeStart):
			switch next {
			case modeStart[m.at]:
				m.at++
				m.parameters = m.parameters[:0]
			case modeStart[0]:
				m.at = 1
			default:
				if m.at == 1 && next == 'c' {
					// The terminal is reset.
					m.set = nil
				}
				m.at = 0
			}
		case (next >= '0' && next <= '9' || next == ';') && len(m.parameters) < mostParameters:
			m.parameters = append(m.parameters, next)
		default:
			if next == 'h' || next == 'l' {
				m.change(next == 'h')
			}
			m.at = 0
			if next == modeStart[0] {
				m.at = 1
			}
		}
	}
}

func (m *terminalModes) change(on bool) {
	for _, parameter := range bytes.Split(m.parameters, []byte(";")) {
		mode, err := strconv.Atoi(string(parameter))
		if err != nil || mode > math.MaxUint16 || mode == synchronizedMode {
			continue
		}
		if on == slices.Contains(usualModes, mode) {
			delete(m.set, mode)
			continue
		}
		if m.set == nil {
			m.set = map[int]bool{}
		}
		m.set[mode] = on
	}
}

// setting is what has another terminal be as this one.
func (m *terminalModes) setting() []byte {
	var modes []int
	for mode := range m.set {
		modes = append(modes, mode)
	}
	slices.SortFunc(modes, func(a, b int) int {
		if first, second := slices.Contains(screenModes, a), slices.Contains(screenModes, b); first != second {
			if first {
				return -1
			}
			return 1
		}
		return a - b
	})
	var setting []byte
	for _, mode := range modes {
		final := "l"
		if m.set[mode] {
			final = "h"
		}
		setting = fmt.Appendf(setting, "%s%d%s", modeStart, mode, final)
	}
	return setting
}
