// The agent: the first process of a DesktopOS Linux guest. It prepares the system, tells the
// worker it is ready, and runs the commands the worker asks for. See README.md.
package main

import (
	"errors"
	"fmt"
	"os"
	"os/signal"
	"path/filepath"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

// What Linux may reach, as Network says: reachLocal and reachInternet.
var reach atomic.Uint32

func logf(format string, arguments ...any) {
	fmt.Fprintf(os.Stderr, "agent: "+format+"\n", arguments...)
}

// The file systems the read-only image needs to run programs, mounted in order.
var mounts = []struct {
	target, kind, options string
	flags                 uintptr
}{
	{"/proc", "proc", "", syscall.MS_NOSUID | syscall.MS_NODEV | syscall.MS_NOEXEC},
	{"/sys", "sysfs", "", syscall.MS_NOSUID | syscall.MS_NODEV | syscall.MS_NOEXEC},
	{"/sys/fs/cgroup", "cgroup2", "", syscall.MS_NOSUID | syscall.MS_NODEV | syscall.MS_NOEXEC},
	{"/dev", "devtmpfs", "mode=0755", syscall.MS_NOSUID},
	{"/dev/pts", "devpts", "mode=0620,ptmxmode=0666", syscall.MS_NOSUID | syscall.MS_NOEXEC},
	{"/dev/shm", "tmpfs", "mode=1777", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/run", "tmpfs", "mode=0755", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/tmp", "tmpfs", "mode=1777", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/var/tmp", "tmpfs", "mode=1777", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/root", "tmpfs", "mode=0700", syscall.MS_NOSUID | syscall.MS_NODEV},
}

func prepare() {
	for _, mount := range mounts {
		os.MkdirAll(mount.target, 0o755)
		options := mount.options
		if mount.kind == "tmpfs" {
			options = sized(options)
		}
		err := syscall.Mount(mount.kind, mount.target, mount.kind, mount.flags, options)
		// The kernel mounts /dev itself.
		if err != nil && err != syscall.EBUSY {
			logf("mounting %s: %v", mount.target, err)
		}
	}
	if err := syscall.Sethostname([]byte("linux")); err != nil {
		logf("setting the host name: %v", err)
	}
	raiseLimits()
	prepareCompression()
	completeDevices()
	openGraphicsNodes()
	followDevices()
	if err := bringUpLoopback(); err != nil {
		logf("bringing up loopback: %v", err)
	}
}

// completeDevices adds what udev adds to /dev on other systems: the links to a process's own descriptors, which shells
// and scripts open by name, and every user's right to mount FUSE file systems, whose driver checks what each may do.
func completeDevices() {
	for name, target := range map[string]string{"fd": "", "stdin": "/0", "stdout": "/1", "stderr": "/2"} {
		if err := os.Symlink("/proc/self/fd"+target, "/dev/"+name); err != nil && !os.IsExist(err) {
			logf("linking /dev/%s: %v", name, err)
		}
	}
	if err := os.Chmod("/dev/fuse", 0o666); err != nil {
		logf("opening /dev/fuse to every user: %v", err)
	}
}

// Every process's exit is collected here, since the agent is the parent of orphans too. A command's
// process is registered as it starts, under the same lock, so its status cannot be collected first.
type reaper struct {
	lock    sync.Mutex
	waiting map[int]chan syscall.WaitStatus
}

var children = reaper{waiting: map[int]chan syscall.WaitStatus{}}

// start runs `begin`, which starts a process, and returns its ID and a channel that receives its
// status.
func (r *reaper) start(begin func() (int, error)) (int, chan syscall.WaitStatus, error) {
	r.lock.Lock()
	defer r.lock.Unlock()
	pid, err := begin()
	if err != nil {
		return 0, nil, err
	}
	channel := make(chan syscall.WaitStatus, 1)
	r.waiting[pid] = channel
	return pid, channel, nil
}

// signal sends a signal to the process group a started process leads, unless its status has been
// collected: its ID may belong to another process by then.
func (r *reaper) signal(pid int, which syscall.Signal) {
	r.lock.Lock()
	defer r.lock.Unlock()
	if _, found := r.waiting[pid]; found {
		syscall.Kill(-pid, which)
	}
}

// collect takes every process that has ended, and drops orphans' statuses.
func (r *reaper) collect() {
	for {
		var status syscall.WaitStatus
		pid, err := syscall.Wait4(-1, &status, syscall.WNOHANG, nil)
		if pid <= 0 || err != nil {
			return
		}
		r.lock.Lock()
		if channel, found := r.waiting[pid]; found {
			delete(r.waiting, pid)
			channel <- status
		}
		r.lock.Unlock()
	}
}

// reap collects ended processes from now on.
func reap() {
	signals := make(chan os.Signal, 16)
	signal.Notify(signals, syscall.SIGCHLD)
	go func() {
		for range signals {
			children.collect()
		}
	}()
}

// The control connection, nil while there is none, and what writes to it.
var link struct {
	sync.Mutex
	connection *os.File
}

var errNotConnected = errors.New("not connected to the worker")

// send writes a message on the control connection.
func send(kind uint32, payload []byte) error {
	link.Lock()
	defer link.Unlock()
	if link.connection == nil {
		return errNotConnected
	}
	return writeMessage(link.connection, kind, payload)
}

// control tells the worker the agent is ready, and connects again whenever the connection ends, as it does when the
// guest is saved and resumed (saving.go). It mounts the disk and the shared folders when the worker says Prepare,
// takes the time and the time zone from it whenever they are sent, and what Linux may reach and the user's name,
// readies Linux to be saved, reclaims memory and lists processes when asked, makes the changes on the host it sends,
// and carries the questions names.go asks, the ports listening.go finds, whether docker.go finds containers running
// and when memory.go finds Linux short of memory.
func control() {
	replays := startReplaying(send)
	connectLookups(send)
	go watchListening(send)
	go watchContainers(send)
	go watchPressure(send)
	go watchApplications(send)

	// Reclaim runs apart, so that the time is set while it does, and answers in the order asked.
	reclaims := make(chan uint64, 16)
	go func() {
		for most := range reclaims {
			freed := reclaim(most)
			if err := send(messageReclaimed, u64Bytes(freed)); err != nil {
				logf("telling the worker: %v", err)
			}
		}
	}()

	for {
		connection, err := vsockConnect(controlPort)
		if err != nil {
			logf("connecting to the worker: %v", err)
			time.Sleep(time.Second)
			continue
		}
		link.Lock()
		link.connection = connection
		link.Unlock()
		err = send(messageHello, append(u32Bytes(protocolVersion), u32Bytes(replays.thread)...))
		if err == nil {
			poke(applications.untold)
			err = serveControl(connection, replays, reclaims)
		}
		link.Lock()
		link.connection = nil
		link.Unlock()
		connection.Close()
		unplugControllers()
		logf("the worker's connection ended: %v", err)
	}
}

// serveControl answers what the worker sends on `connection` until it ends.
func serveControl(connection *os.File, replays *replayer, reclaims chan<- uint64) error {
	for {
		received, err := readMessage(connection)
		if err != nil {
			return err
		}
		body := fields{bytes: received.payload}
		switch received.kind {
		case messagePrepare:
			prepareAll()
		case messageTime:
			now := syscall.NsecToTimeval(body.i64())
			if body.failed {
				continue
			}
			if err := syscall.Settimeofday(&now); err != nil {
				logf("setting the time: %v", err)
			}
		case messageZone:
			name, rules := body.text(), body.text()
			if !body.failed {
				setZone(name, []byte(rules))
			}
		case messageRandom:
			addRandomness(received.payload)
		case messageNetwork:
			flags := body.u32()
			if !body.failed && flags != 0 {
				reach.Store(flags)
				relayConnections()
			}
		case messageUser:
			name := body.text()
			if !body.failed {
				setUser(name)
				if err := send(messageHome, textBytes(user.home)); err != nil {
					return err
				}
			}
		case messageSave:
			if flags := body.u32(); !body.failed && flags&saveTerminals != 0 {
				savingTold()
			}
			dropCaches()
			if err := send(messageSaving, nil); err != nil {
				return err
			}
		case messageResolved, messageResolvedAddress:
			answerLookup(received.payload)
		case messageReclaim:
			most := body.u64()
			if !body.failed {
				reclaims <- most
			}
		case messageChanges:
			replays.batches <- received.payload
		case messageLinkOpened:
			request, opened := body.u32(), body.u32()
			if !body.failed {
				linkOpened(request, opened != 0)
			}
		case messageProcesses:
			if err := send(messageProcessList, processList()); err != nil {
				logf("telling the worker: %v", err)
			}
		}
	}
}

// serveHost serves the user's files on each connection the host makes to filesPort, which `listener` listens on
// (files.go).
func serveHost(listener int) {
	for {
		connection, err := vsockAccept(listener, false)
		if err != nil {
			logf("accepting: %v", err)
			time.Sleep(time.Second)
			continue
		}
		go serveFiles(connection)
	}
}

func main() {
	if os.Getpid() != 1 {
		switch filepath.Base(os.Args[0]) {
		case openerName:
			os.Exit(openLink(os.Args[1:]))
		case elevatorName:
			os.Exit(elevate(os.Args[1:]))
		case desktopName:
			os.Exit(runOnDesktop(os.Args[1:]))
		}
		if len(os.Args) > 2 && os.Args[1] == activateCommand {
			activate(os.Args[2:])
		}
	}
	if os.Getpid() == 1 {
		raiseOpenFiles()
		prepare()
	}
	reap()
	serveNames()
	serveSession()
	serveLinks()
	serveElevator()
	serveDesktop()

	listener, err := vsockListen(commandPort)
	if err != nil {
		logf("listening: %v", err)
	} else {
		go func() {
			for {
				connection, err := vsockAccept(listener, false)
				if err != nil {
					logf("accepting: %v", err)
					time.Sleep(time.Second)
					continue
				}
				go func() {
					commandStarted()
					defer commandEnded()
					serve(connection)
				}()
			}
		}()
	}
	go serveForwards()
	// Listening before the worker hears the agent is ready, which is when it connects.
	if files, err := vsockListen(filesPort); err != nil {
		logf("listening for the host's file requests: %v", err)
	} else {
		go serveHost(files)
	}
	if docker, err := vsockListen(dockerPort); err != nil {
		logf("listening for connections to Docker: %v", err)
	} else {
		go serveDocker(docker)
	}
	if controllers, err := vsockListen(controllerPort); err != nil {
		logf("listening for game controllers: %v", err)
	} else {
		go serveControllers(controllers)
	}
	go control()

	// The first process must never end: Linux stops when it does.
	select {}
}
