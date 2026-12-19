package main

// The host's game controllers. The worker connects for each, says what it is and then what it reports, and the agent
// makes a HID device of the same identity of it, so that Linux's own drivers and programs find the controller they
// know, with its lights, rumble and motion: what they ask of it and send it goes back to the worker. See
// services/vms.md#game-controllers in DesktopOS, and devices.go for how programs learn of it.

import (
	"encoding/binary"
	"os"
	"strconv"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

// Linux's interface to a HID device a program makes, from <linux/uhid.h>: what is written to /dev/uhid and read from
// it, each a 32-bit type and what it has.
const (
	uhidOpen           = 4
	uhidClose          = 5
	uhidOutput         = 6
	uhidGetReport      = 9
	uhidGetReportReply = 10
	uhidCreate         = 11
	uhidInput          = 12
	uhidSetReport      = 13
	uhidSetReportReply = 14

	uhidFeature     = 0
	uhidOutputKind  = 1
	uhidMostData    = 4096
	uhidLargest     = 4 + 4 + 2 + 2 + uhidMostData + 280
	uhidNameLength  = 128
	uhidOtherLength = 64
)

// How long a controller's driver has what it reports after it opens it, whether or not a program has it open: some
// ask it questions that its reports answer as they start.
const controllerSettling = 10 * time.Second

// The most that controllers are waited for to go.
const controllersLeave = time.Second

// controller is one of the host's game controllers in Linux.
type controller struct {
	device *os.File

	// What is written to the worker, and whether Linux has the device open, since when, and whether the worker was
	// last told that what it reports is wanted.
	lock       sync.Mutex
	connection *os.File
	opened     bool
	openedAt   time.Time
	told       bool

	// Linux's requests the worker has yet to answer: for the report of each that asks for one, its ID, or -1.
	asked map[uint32]int
}

// The controllers Linux has, to tell when a program opens one or none has one open any longer, and whether one does.
var controllers struct {
	sync.Mutex
	all  map[*controller]bool
	held bool
}

var controllersMade atomic.Uint32

// serveControllers makes a device of each controller the worker connects for.
func serveControllers(listener int) {
	for {
		connection, err := vsockAccept(listener, true)
		if err != nil {
			logf("accepting: %v", err)
			time.Sleep(time.Second)
			continue
		}
		go serveController(connection)
	}
}

// serveController makes a controller's device, which lasts until the connection ends.
func serveController(connection *os.File) {
	defer connection.Close()
	first, err := readMessage(connection)
	if err != nil || first.kind != messageController {
		logf("a game controller's connection: %v", errMalformed)
		return
	}
	body := fields{bytes: first.payload}
	bus, vendor, product, version := body.u32(), body.u32(), body.u32(), body.u32()
	name, serial := body.text(), body.text()
	descriptor := body.bytes
	if body.failed || len(descriptor) > uhidMostData {
		logf("a game controller's connection: %v", errMalformed)
		return
	}
	device, err := os.OpenFile("/dev/uhid", os.O_RDWR|syscall.O_NONBLOCK|syscall.O_CLOEXEC, 0)
	if err != nil {
		logf("making %s: %v", name, err)
		return
	}

	event := u32Bytes(uhidCreate)
	padded := func(text string, length int) {
		field := make([]byte, length)
		copy(field[:length-1], text)
		event = append(event, field...)
	}
	padded(name, uhidNameLength)
	padded("desktop/controller"+strconv.Itoa(int(controllersMade.Add(1))), uhidOtherLength)
	padded(serial, uhidOtherLength)
	event = binary.LittleEndian.AppendUint16(event, uint16(len(descriptor)))
	event = binary.LittleEndian.AppendUint16(event, uint16(bus))
	for _, number := range []uint32{vendor, product, version, 0} {
		event = binary.LittleEndian.AppendUint32(event, number)
	}
	if _, err := device.Write(append(event, descriptor...)); err != nil {
		logf("making %s: %v", name, err)
		device.Close()
		return
	}

	c := &controller{device: device, connection: connection, asked: map[uint32]int{}}
	controllers.Lock()
	if controllers.all == nil {
		controllers.all = map[*controller]bool{}
	}
	controllers.all[c] = true
	controllers.Unlock()
	go c.followDevice()
	if err := c.followWorker(); err != nil {
		logf("%s: %v", name, err)
	}
	device.Close()
	controllers.Lock()
	delete(controllers.all, c)
	controllers.Unlock()
}

// unplugControllers ends those the worker gave, which went with its connection, and waits until Linux has none of them:
// a driver may refuse a controller it has already, and the same ones are about to be given again.
func unplugControllers() {
	controllers.Lock()
	for c := range controllers.all {
		c.connection.Close()
	}
	controllers.Unlock()
	for deadline := time.Now().Add(controllersLeave); time.Now().Before(deadline); time.Sleep(time.Millisecond) {
		controllers.Lock()
		left := len(controllers.all)
		controllers.Unlock()
		if left == 0 {
			return
		}
	}
	logf("the game controllers are slow to go")
}

// followWorker gives the device what the worker sends, until the connection ends, as it does when the controller is
// unplugged.
func (c *controller) followWorker() error {
	for {
		received, err := readMessage(c.connection)
		if err == errMalformed {
			return err
		}
		if err != nil {
			return nil
		}
		switch received.kind {
		case messageControllerInput:
			report := received.payload[:min(len(received.payload), uhidMostData)]
			event := binary.LittleEndian.AppendUint16(u32Bytes(uhidInput), uint16(len(report)))
			if _, err := c.device.Write(append(event, report...)); err != nil {
				return err
			}
		case messageReport:
			body := fields{bytes: received.payload}
			request, status := body.u32(), body.u32()
			if body.failed {
				return errMalformed
			}
			c.lock.Lock()
			report, found := c.asked[request]
			delete(c.asked, request)
			c.lock.Unlock()
			if !found {
				continue
			}
			answer := uint32(uhidSetReportReply)
			if report >= 0 {
				answer = uhidGetReportReply
			}
			event := append(u32Bytes(answer), u32Bytes(request)...)
			event = binary.LittleEndian.AppendUint16(event, uint16(status))
			if report >= 0 {
				// Linux has a report with its ID before it, and 0 for one without.
				data := append([]byte{byte(report)}, body.bytes[:min(len(body.bytes), uhidMostData-1)]...)
				event = append(binary.LittleEndian.AppendUint16(event, uint16(len(data))), data...)
			}
			if _, err := c.device.Write(event); err != nil {
				return err
			}
		}
	}
}

// followDevice tells the worker what Linux asks of the device, until it is closed.
func (c *controller) followDevice() {
	buffer := make([]byte, uhidLargest)
	for {
		count, err := c.device.Read(buffer)
		if err != nil || count < 4 {
			// The worker may have ended the connection, or Linux failed the device, which ends it.
			c.connection.Close()
			return
		}
		event := fields{bytes: buffer[4:count]}
		switch binary.LittleEndian.Uint32(buffer) {
		case uhidOpen:
			c.lock.Lock()
			c.opened, c.openedAt = true, time.Now()
			c.lock.Unlock()
			c.tellUse()
			time.AfterFunc(controllerSettling, c.tellUse)
		case uhidClose:
			c.lock.Lock()
			c.opened = false
			c.lock.Unlock()
			c.tellUse()
		case uhidOutput:
			data := event.take(uhidMostData)
			size := int(event.u16())
			if !event.failed && size > 0 && size <= uhidMostData {
				c.send(0, outputReport, data[0], data[1:size])
			}
		case uhidGetReport:
			request := event.u32()
			which := event.take(2)
			if event.failed {
				continue
			}
			if which[1] != uhidFeature {
				c.refuse(uhidGetReportReply, request)
				continue
			}
			c.ask(request, int(which[0]))
			c.write(messageGetReport, append(u32Bytes(request), u32Bytes(uint32(which[0]))...))
		case uhidSetReport:
			request := event.u32()
			which := event.take(2)
			data := event.take(int(event.u16()))
			if event.failed || len(data) == 0 {
				c.refuse(uhidSetReportReply, request)
				continue
			}
			kind := uint32(featureReport)
			if which[1] == uhidOutputKind {
				kind = outputReport
			}
			c.ask(request, -1)
			c.send(request, kind, which[0], data[1:])
		}
	}
}

// refuse answers a request of Linux's that cannot be passed on.
func (c *controller) refuse(answer, request uint32) {
	event := append(u32Bytes(answer), u32Bytes(request)...)
	c.device.Write(binary.LittleEndian.AppendUint16(event, uint16(syscall.EIO)))
}

// ask notes a request of Linux's: for the report with the ID `report`, or with -1 for none.
func (c *controller) ask(request uint32, report int) {
	c.lock.Lock()
	c.asked[request] = report
	c.lock.Unlock()
}

// send passes on a report Linux sends the controller.
func (c *controller) send(request, kind uint32, report byte, body []byte) {
	message := append(append(u32Bytes(request), u32Bytes(kind)...), u32Bytes(uint32(report))...)
	c.write(messageSetReport, append(message, body...))
}

func (c *controller) write(kind uint32, payload []byte) {
	c.lock.Lock()
	defer c.lock.Unlock()
	// Its failure is the connection's end, which followWorker finds.
	writeMessage(c.connection, kind, payload)
}

// tellUse tells the worker whether what the controller reports is wanted, when that has changed: while a program has a
// controller open, and for a while after its driver opened it, which it may do for good.
func (c *controller) tellUse() {
	controllers.Lock()
	held := controllers.held
	controllers.Unlock()
	c.lock.Lock()
	defer c.lock.Unlock()
	wanted := c.opened && (held || time.Since(c.openedAt) < controllerSettling)
	if wanted == c.told {
		return
	}
	c.told = wanted
	use := uint32(0)
	if wanted {
		use = 1
	}
	writeMessage(c.connection, messageControllerUse, u32Bytes(use))
}

// controllersHeld takes note of whether a program has a controller open.
func controllersHeld(held bool) {
	controllers.Lock()
	changed := controllers.held != held
	controllers.held = held
	var all []*controller
	for c := range controllers.all {
		all = append(all, c)
	}
	controllers.Unlock()
	if changed {
		for _, c := range all {
			c.tellUse()
		}
	}
}
