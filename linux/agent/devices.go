package main

// What udev does on other systems for the devices that come and go: those of the host's game controllers
// (controllers.go), and those a program makes with /dev/uinput, as Steam does of a controller. Every user may open them,
// what each is is written where libudev looks for it, and its listeners are told once it has been.

import (
	"encoding/binary"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const (
	// Where libudev looks, which every environment has mounted.
	deviceRecords = "/run/udev"

	// Linux's protocol for telling of devices, and its groups: who listens to Linux itself, and to udev.
	netlinkUevent = 15
	ueventKernel  = 1
	ueventUdev    = 2

	// What begins a message of libudev's, before its properties.
	udevMagic  = 0xfeedcafe
	udevHeader = 40

	inputDevices = "/dev/input"
)

// followDevices readies /dev and /run/udev for devices, and deals with each that comes or goes from now on.
func followDevices() {
	// Programs watch the directory for devices to come, so it is there before one is.
	for _, directory := range []string{inputDevices, deviceRecords + "/data"} {
		if err := os.MkdirAll(directory, 0o755); err != nil {
			logf("making %s: %v", directory, err)
		}
	}
	// libudev listens to udev only where this is.
	if err := os.WriteFile(deviceRecords+"/control", nil, 0o644); err != nil {
		logf("writing %s/control: %v", deviceRecords, err)
	}
	// What a program makes with it is a device of Linux's own, which the host knows nothing of.
	if err := os.Chmod("/dev/uinput", 0o666); err != nil {
		logf("opening /dev/uinput to every user: %v", err)
	}

	socket, err := syscall.Socket(syscall.AF_NETLINK, syscall.SOCK_RAW|syscall.SOCK_CLOEXEC, netlinkUevent)
	if err == nil {
		err = syscall.Bind(socket, &syscall.SockaddrNetlink{Family: syscall.AF_NETLINK, Groups: ueventKernel})
	}
	if err != nil {
		logf("listening for devices: %v", err)
		return
	}
	watcher, err := syscall.InotifyInit1(syscall.IN_CLOEXEC)
	if err == nil {
		_, err = syscall.InotifyAddWatch(watcher, inputDevices, syscall.IN_OPEN|syscall.IN_CLOSE)
	}
	if err != nil {
		logf("watching %s: %v", inputDevices, err)
		return
	}
	go watchHeld(watcher)
	go func() {
		buffer := make([]byte, 64<<10)
		for {
			count, _, err := syscall.Recvfrom(socket, buffer, 0)
			if err == syscall.EINTR || err == syscall.ENOBUFS {
				continue
			}
			if err != nil {
				logf("listening for devices: %v", err)
				return
			}
			if event, ok := parseDeviceEvent(buffer[:count]); ok {
				event.deal(socket, watcher)
			}
		}
	}()
}

// deviceEvent is what Linux says of a device: its fields, as KEY=VALUE, and those used here.
type deviceEvent struct {
	fields                          []string
	action, path, subsystem, device string
	number                          string
}

// parseDeviceEvent reads an event of a device dealt with here: a line of what happened, then its fields, each ended by
// a zero byte.
func parseDeviceEvent(message []byte) (deviceEvent, bool) {
	var event deviceEvent
	var major, minor string
	for _, field := range strings.Split(strings.TrimRight(string(message), "\x00"), "\x00") {
		key, value, found := strings.Cut(field, "=")
		if !found {
			continue
		}
		switch key {
		case "ACTION":
			event.action = value
		case "DEVPATH":
			event.path = value
		case "SUBSYSTEM":
			event.subsystem = value
		case "MAJOR":
			major = value
		case "MINOR":
			minor = value
		case "DEVNAME":
			event.device = "/dev/" + value
			field = "DEVNAME=" + event.device
		}
		event.fields = append(event.fields, field)
	}
	if major != "" {
		event.number = major + ":" + minor
	}
	return event, event.subsystem == "input" || event.subsystem == "hidraw"
}

// deal readies a device that came for programs, and forgets one that went; then tells libudev's listeners.
func (e deviceEvent) deal(socket, watcher int) {
	record := deviceRecords + "/data/+" + e.subsystem + ":" + filepath.Base(e.path)
	if e.number != "" {
		record = deviceRecords + "/data/c" + e.number
	}
	var properties []string
	if e.action == "remove" {
		os.Remove(record)
	} else {
		if e.device != "" {
			if err := os.Chmod(e.device, 0o666); err != nil {
				logf("opening %s to every user: %v", e.device, err)
			}
			if e.subsystem == "hidraw" {
				syscall.InotifyAddWatch(watcher, e.device, syscall.IN_OPEN|syscall.IN_CLOSE)
			}
		}
		if e.subsystem == "input" {
			properties = inputProperties("/sys" + e.path)
		}
		// When it was readied, in microseconds, without which libudev takes it as not yet being so.
		var since syscall.Sysinfo_t
		syscall.Sysinfo(&since)
		text := "I:" + strconv.FormatInt(int64(since.Uptime)*1000000, 10) + "\n"
		for _, property := range properties {
			text += "E:" + property + "\n"
		}
		if err := os.WriteFile(record, []byte(text+"V:1\n"), 0o644); err != nil {
			logf("writing %s: %v", record, err)
		}
	}
	e.tell(socket, properties)
}

// tell sends the event to libudev's listeners as udev does, with what is known of the device beside Linux's fields.
func (e deviceEvent) tell(socket int, properties []string) {
	body := strings.Join(append(append([]string{}, e.fields...), properties...), "\x00") + "\x00"
	message := append([]byte("libudev\x00"), binary.BigEndian.AppendUint32(nil, udevMagic)...)
	for _, number := range []uint32{udevHeader, udevHeader, uint32(len(body))} {
		message = binary.NativeEndian.AppendUint32(message, number)
	}
	// A listener filters by the subsystem's hash; the device type's and the tags' are none.
	message = binary.BigEndian.AppendUint32(message, murmur(e.subsystem))
	message = append(message, make([]byte, udevHeader-len(message))...)
	to := &syscall.SockaddrNetlink{Family: syscall.AF_NETLINK, Groups: ueventUdev}
	// It is refused where nothing listens.
	if err := syscall.Sendto(socket, append(message, body...), 0, to); err != nil && err != syscall.ECONNREFUSED {
		logf("telling of %s: %v", e.path, err)
	}
}

// murmur is MurmurHash2 of `text`, seeded with 0, which libudev filters by.
func murmur(text string) uint32 {
	const multiplier = 0x5bd1e995
	data := []byte(text)
	hash := uint32(len(data))
	for ; len(data) >= 4; data = data[4:] {
		word := binary.LittleEndian.Uint32(data) * multiplier
		hash = hash*multiplier ^ (word^word>>24)*multiplier
	}
	for i := len(data) - 1; i >= 0; i-- {
		hash ^= uint32(data[i]) << (8 * i)
		if i == 0 {
			hash *= multiplier
		}
	}
	hash = (hash ^ hash>>13) * multiplier
	return hash ^ hash>>15
}

// Linux's numbers for the keys and buttons, axes and properties an input device is told by, from
// <linux/input-event-codes.h>.
const (
	lastRowKey      = 31
	buttonMouse     = 0x110
	buttonFinger    = 0x145
	buttonTouch     = 0x14a
	hasMotionSensor = 6
	eventKey        = 1
	eventSwitch     = 5
)

// The buttons only a joystick or a gamepad has, first and last.
var joystickButtons = [][2]int{{0x120, 0x13f}, {0x220, 0x223}, {0x2c0, 0x2e7}}

// inputProperties says what an input device is as udev does, by what Linux says it has. `path` is the device's in
// /sys, or that of one of its nodes.
func inputProperties(path string) []string {
	if !strings.HasPrefix(filepath.Base(path), "input") {
		path = filepath.Dir(path)
	}
	keys := bitmap(path + "/capabilities/key")
	kind := ""
	switch {
	case bitmap(path + "/properties")(hasMotionSensor):
		kind = "ACCELEROMETER"
	case keys(buttonFinger) && keys(buttonTouch):
		kind = "TOUCHPAD"
	case keys(buttonMouse):
		kind = "MOUSE"
	}
	for _, buttons := range joystickButtons {
		for button := buttons[0]; button <= buttons[1] && kind == ""; button++ {
			if keys(button) {
				kind = "JOYSTICK"
			}
		}
	}
	events := bitmap(path + "/capabilities/ev")
	switch {
	case kind != "":
	case events(eventSwitch):
		kind = "SWITCH"
	case events(eventKey):
		kind = "KEYBOARD"
		for key := 1; key <= lastRowKey; key++ {
			if !keys(key) {
				kind = "KEY"
			}
		}
	default:
		return []string{"ID_INPUT=1"}
	}
	return []string{"ID_INPUT=1", "ID_INPUT_" + kind + "=1"}
}

// bitmap reads a list of bits from /sys, 64 to a word and the last first, and returns whether one is set.
func bitmap(path string) func(bit int) bool {
	text, _ := os.ReadFile(path)
	words := strings.Fields(string(text))
	return func(bit int) bool {
		at := len(words) - 1 - bit/64
		if at < 0 {
			return false
		}
		word, _ := strconv.ParseUint(words[at], 16, 64)
		return word>>(bit%64)&1 != 0
	}
}

// watchHeld follows whether a program has a controller's device open, looking each time one is opened or closed.
func watchHeld(watcher int) {
	buffer := make([]byte, 4096)
	for {
		if _, err := syscall.Read(watcher, buffer); err != nil && err != syscall.EINTR {
			logf("watching %s: %v", inputDevices, err)
			return
		}
		// A program opens each in turn as it looks for controllers.
		time.Sleep(100 * time.Millisecond)
		controllersHeld(deviceHeld())
	}
}

// deviceHeld says whether a process has a controller's device open.
func deviceHeld() bool {
	descriptors, _ := filepath.Glob("/proc/[0-9]*/fd/*")
	for _, descriptor := range descriptors {
		// A path as it is in the process's namespace, or the end of one.
		if target, err := os.Readlink(descriptor); err == nil &&
			(strings.Contains(target, "/input/event") || strings.Contains(target, "/input/js") ||
				strings.HasPrefix(filepath.Base(target), "hidraw")) {
			return true
		}
	}
	return false
}
