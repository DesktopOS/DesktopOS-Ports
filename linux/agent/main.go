// The agent: the first process of a DesktopOS Linux guest. It prepares the system, tells the
// monitor it is ready, and runs the commands the monitor asks for. See README.md.
package main

import (
	"fmt"
	"os"
	"os/signal"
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
		err := syscall.Mount(mount.kind, mount.target, mount.kind, mount.flags, mount.options)
		// The kernel mounts /dev itself.
		if err != nil && err != syscall.EBUSY {
			logf("mounting %s: %v", mount.target, err)
		}
	}
	if err := syscall.Sethostname([]byte("linux")); err != nil {
		logf("setting the host name: %v", err)
	}
	if err := bringUpLoopback(); err != nil {
		logf("bringing up loopback: %v", err)
	}
	prepareDisk()
	prepareFolders()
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

// control tells the monitor the agent is ready, takes the time from it whenever it is sent, and what Linux may reach
// and the user's name once, reclaims memory and lists processes when asked, makes the changes on the host it sends,
// and carries the questions names.go asks, the ports listening.go finds, whether docker.go finds containers
// running and when memory.go finds Linux short of memory. The connection stays open: the monitor sees the agent
// end when it closes.
func control() {
	connection, err := vsockConnect(controlPort)
	if err != nil {
		logf("connecting to the monitor: %v", err)
		return
	}
	var writing sync.Mutex
	send := func(kind uint32, payload []byte) error {
		writing.Lock()
		defer writing.Unlock()
		return writeMessage(connection, kind, payload)
	}
	replays := startReplaying(send)
	if err := send(messageHello, append(u32Bytes(protocolVersion), u32Bytes(replays.thread)...)); err != nil {
		logf("telling the monitor: %v", err)
		return
	}

	connectLookups(send)
	go watchListening(send)
	go watchContainers(send)
	go watchPressure(send)

	// Reclaim runs apart, so that the time is set while it does, and answers in the order asked.
	reclaims := make(chan uint64, 16)
	go func() {
		for most := range reclaims {
			freed := reclaim(most)
			writing.Lock()
			err := writeMessage(connection, messageReclaimed, u64Bytes(freed))
			writing.Unlock()
			if err != nil {
				logf("telling the monitor: %v", err)
			}
		}
	}()

	for {
		received, err := readMessage(connection)
		if err != nil {
			logf("the monitor's connection ended: %v", err)
			return
		}
		body := fields{bytes: received.payload}
		switch received.kind {
		case messageTime:
			now := syscall.NsecToTimeval(body.i64())
			if body.failed {
				continue
			}
			if err := syscall.Settimeofday(&now); err != nil {
				logf("setting the time: %v", err)
			}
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
		case messageProcesses:
			list := processList()
			writing.Lock()
			err := writeMessage(connection, messageProcessList, list)
			writing.Unlock()
			if err != nil {
				logf("telling the monitor: %v", err)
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
	if os.Getpid() == 1 {
		prepare()
	}
	reap()
	serveNames()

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
	// Listening before the monitor hears the agent is ready, which is when it connects.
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
	go control()

	// The first process must never end: Linux stops when it does.
	select {}
}
