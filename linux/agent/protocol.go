package main

import (
	"encoding/binary"
	"errors"
	"io"
)

// The agent's side of the protocol it and the worker speak over vsock. DesktopOS's
// services/vms/agent.md is its description, and services/vms/agent.h the worker's side.

const (
	// The host port the agent tells the worker it is ready on, the guest port it takes commands on, the host port it
	// relays each connection elsewhere to, the guest port the worker passes each connection to a server in Linux
	// to, the guest port it serves the user's files to the host on, the guest port the worker passes each
	// connection to Docker's socket to, the guest port it gives each game controller on, and the host port the agent
	// connects to for each command of the host's a program in Linux runs.
	controlPort    = 1024
	commandPort    = 1024
	relayPort      = 1025
	forwardPort    = 1025
	filesPort      = 1026
	dockerPort     = 1027
	controllerPort = 1028
	desktopPort    = 1026

	protocolVersion = 19

	// The most bytes a message carries: a message with its header fits in 64 KB.
	mostPayload = 64<<10 - 8
)

// Message types.
const (
	messageHello           = 1
	messageTime            = 2
	messageStart           = 3
	messageInput           = 4
	messageInputEnd        = 5
	messageResize          = 6
	messageOutput          = 7
	messageExit            = 8
	messageReclaim         = 9
	messageReclaimed       = 10
	messageProcesses       = 11
	messageProcessList     = 12
	messageUser            = 13
	messageNetwork         = 14
	messageResolve         = 15
	messageResolved        = 16
	messageResolveAddress  = 17
	messageResolvedAddress = 18
	messageConnect         = 19
	messageConnected       = 20
	messageDatagram        = 21
	messageListening       = 22
	messageForward         = 23
	messageChanges         = 24
	messageReplayed        = 25
	messageList            = 26
	messageOpen            = 27
	messageRead            = 28
	messageWrite           = 29
	messageClose           = 30
	messageSync            = 31
	messageMake            = 32
	messageRemove          = 33
	messageRename          = 34
	messageChange          = 35
	messageSpace           = 36
	messageReadLink        = 37
	messageWatch           = 38
	messageUnwatch         = 39
	messageAnswer          = 40
	messageContainers      = 41
	messagePressure        = 42
	messagePrepare         = 43
	messageSave            = 44
	messageSaving          = 45
	messageRandom          = 46
	messageApplication     = 47
	messageApplications    = 48
	messageHome            = 49
	messageOpenLink        = 50
	messageLinkOpened      = 51
	messageZone            = 52
	messageController      = 53
	messageControllerInput = 54
	messageControllerUse   = 55
	messageGetReport       = 56
	messageSetReport       = 57
	messageReport          = 58
	messageDesktop         = 59
	messageDesktopAnswer   = 60
)

// What Desktop has in place of a command's allowed for a program of an application, which no command started: what the
// person allows the guest's applications.
const desktopApplication = 0xffffffff

// DesktopAnswer's statuses.
const (
	desktopReady   = 0
	desktopRefused = 1
	desktopBusy    = 2
)

// Resolved's and ResolvedAddress's statuses.
const (
	resolveFound   = 0
	resolveMissing = 1
	resolveRefused = 2
	resolveFailed  = 3
)

// Connect's protocols, as IP numbers them.
const (
	protocolTCP = 6
	protocolUDP = 17
)

// Network's flags.
const (
	reachLocal    = 1
	reachInternet = 2
)

// Start's flags.
const (
	startTerminal = 1
	startInstall  = 2
	// The arguments are an application's ID and the files and URLs it opens, and the command is its own.
	startApplication = 4
	// The environment is readied and nothing is run, the person asked as for a command.
	startPrepare = 8
)

// Save's flags.
const (
	// A command on a terminal keeps it, for the Terminal it ran in to come back to (terminals.go).
	saveTerminals = 1
)

// SetReport's kinds of report.
const (
	outputReport  = 1
	featureReport = 2
)

// Exit's kinds.
const (
	exitCode   = 0
	exitSignal = 1
)

var errMalformed = errors.New("malformed message")

type message struct {
	kind    uint32
	payload []byte
}

func readMessage(reader io.Reader) (message, error) {
	var header [8]byte
	if _, err := io.ReadFull(reader, header[:]); err != nil {
		return message{}, err
	}
	kind := binary.LittleEndian.Uint32(header[0:])
	size := binary.LittleEndian.Uint32(header[4:])
	if size > mostPayload {
		return message{}, errMalformed
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(reader, payload); err != nil {
		return message{}, err
	}
	return message{kind, payload}, nil
}

func writeMessage(writer io.Writer, kind uint32, payload []byte) error {
	buffer := make([]byte, 8+len(payload))
	binary.LittleEndian.PutUint32(buffer[0:], kind)
	binary.LittleEndian.PutUint32(buffer[4:], uint32(len(payload)))
	copy(buffer[8:], payload)
	_, err := writer.Write(buffer)
	return err
}

// A reader of a message's fields, in order. The first field it cannot read makes it fail, and
// every later read returns zero.
type fields struct {
	bytes  []byte
	failed bool
}

func (f *fields) take(count int) []byte {
	if f.failed || len(f.bytes) < count {
		f.failed = true
		return nil
	}
	taken := f.bytes[:count]
	f.bytes = f.bytes[count:]
	return taken
}

func (f *fields) u16() uint16 {
	if taken := f.take(2); taken != nil {
		return binary.LittleEndian.Uint16(taken)
	}
	return 0
}

func (f *fields) u32() uint32 {
	if taken := f.take(4); taken != nil {
		return binary.LittleEndian.Uint32(taken)
	}
	return 0
}

func (f *fields) i64() int64 {
	if taken := f.take(8); taken != nil {
		return int64(binary.LittleEndian.Uint64(taken))
	}
	return 0
}

func (f *fields) u64() uint64 {
	if taken := f.take(8); taken != nil {
		return binary.LittleEndian.Uint64(taken)
	}
	return 0
}

func (f *fields) text() string {
	return string(f.take(int(f.u32())))
}

func (f *fields) texts() []string {
	count := f.u32()
	if count > mostPayload/4 {
		f.failed = true
		return nil
	}
	found := make([]string, 0, count)
	for i := uint32(0); i < count && !f.failed; i++ {
		found = append(found, f.text())
	}
	return found
}

func textBytes(value string) []byte {
	return append(u32Bytes(uint32(len(value))), value...)
}

func u32Bytes(value uint32) []byte {
	return binary.LittleEndian.AppendUint32(nil, value)
}

func u64Bytes(value uint64) []byte {
	return binary.LittleEndian.AppendUint64(nil, value)
}
