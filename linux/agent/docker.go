package main

// Docker: the engine runs in Linux, from the image, as root. The worker connects to dockerPort for each connection a
// program on the host makes to Docker's socket, and the agent relays it to the engine's, starting the engine first if
// it is not running. Containers' control groups are under dockerCgroup, which the agent watches: while it holds a
// process, a container runs, and the worker is told, so that it counts the guest as in use. The engine is stopped
// once it has had neither a connection nor a running container for dockerIdle, since even idle it keeps the guest
// from pausing. Containers look names up at their bridge's address, where the agent answers as it does at
// 127.0.0.53. See DesktopOS's services/vms.md#docker.

import (
	"errors"
	"io"
	"net"
	"net/netip"
	"os"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	dockerSocket = "/run/docker.sock"
	dockerCgroup = "/sys/fs/cgroup/docker"

	// Where the engine keeps images, containers and volumes: on the disk, or without one, in memory.
	dockerData       = diskMount + "/docker"
	dockerDataMemory = "/run/docker-data"

	// The default bridge's address, which the engine is told to give containers as their name server, and its
	// network.
	dockerBridge = "172.17.0.1/16"

	// How long a connection waits for the engine to start.
	dockerStartWait = time.Minute

	// How long the engine runs with no connection and no container running, and then how long it is given to stop
	// before it is killed.
	dockerIdle     = 30 * time.Second
	dockerStopWait = 15 * time.Second
)

// The address containers ask for names at.
var containerNames = netip.AddrPortFrom(netip.MustParseAddr("172.17.0.1"), 53)

// The engine, while it runs.
var engine struct {
	sync.Mutex
	running bool
	pid     int
	// Closed when the engine ends.
	ended chan struct{}
	// The ended channel of the engine the agent last stopped, whose end is not worth a log line.
	stopped chan struct{}
}

// What uses the engine: connections to it, and whether a container runs. With neither, idle stops it after
// dockerIdle.
var engineUse struct {
	sync.Mutex
	connections int
	containers  bool
	idle        *time.Timer
}

// useEngine counts a connection's start or end, `delta` 1 or -1.
func useEngine(delta int) {
	engineUse.Lock()
	defer engineUse.Unlock()
	engineUse.connections += delta
	engineUsed()
}

// containersRunning says whether a container runs.
func containersRunning(running bool) {
	engineUse.Lock()
	defer engineUse.Unlock()
	engineUse.containers = running
	engineUsed()
}

// engineUsed starts the idle timer when nothing uses the engine, and stops it otherwise. Under engineUse's lock.
func engineUsed() {
	if engineUse.idle != nil {
		engineUse.idle.Stop()
		engineUse.idle = nil
	}
	if engineUse.connections == 0 && !engineUse.containers {
		engineUse.idle = time.AfterFunc(dockerIdle, stopIdleEngine)
	}
}

// stopIdleEngine stops the engine if nothing has used it since the timer was set, and returns once it has ended. A
// connection meanwhile waits in startEngine.
func stopIdleEngine() {
	engine.Lock()
	defer engine.Unlock()
	engineUse.Lock()
	idle := engineUse.connections == 0 && !engineUse.containers
	engineUse.Unlock()
	if !idle || !engine.running {
		return
	}
	engine.stopped = engine.ended
	syscall.Kill(engine.pid, syscall.SIGTERM)
	select {
	case <-engine.ended:
	case <-time.After(dockerStopWait):
		logf("the Docker engine did not stop; it is killed")
		syscall.Kill(-engine.pid, syscall.SIGKILL)
		<-engine.ended
	}
	engine.running = false
}

// startEngine starts the engine unless it is running, and returns once its socket takes connections.
func startEngine() error {
	engine.Lock()
	defer engine.Unlock()
	if engine.running {
		return nil
	}
	data := dockerData
	if !diskMounted {
		data = dockerDataMemory
	}
	arguments := []string{
		"dockerd",
		"--data-root=" + data,
		"--host=unix://" + dockerSocket,
		// No firewall rules: Linux's netfilter has no address translation, and the agent relays what containers send
		// elsewhere.
		"--iptables=false",
		"--ip6tables=false",
		"--bip=" + dockerBridge,
		"--dns=" + containerNames.Addr().String(),
		"--log-level=error",
	}
	attributes := &syscall.ProcAttr{
		Dir:   "/",
		Env:   []string{"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root"},
		Files: []uintptr{devNull().Fd(), 2, 2},
		Sys:   &syscall.SysProcAttr{Setsid: true},
	}
	os.Remove(dockerSocket)
	pid, status, err := children.start(func() (int, error) {
		return syscall.ForkExec("/usr/bin/dockerd", arguments, attributes)
	})
	if err != nil {
		return err
	}
	ended := make(chan struct{})
	engine.running, engine.pid, engine.ended = true, pid, ended
	go func() {
		got := <-status
		// Closed first: stopIdleEngine waits for it holding the lock.
		close(ended)
		engine.Lock()
		if engine.stopped != ended {
			logf("the Docker engine ended (%d)", got.ExitStatus())
		}
		if engine.ended == ended {
			engine.running = false
		}
		engine.Unlock()
	}()

	deadline := time.Now().Add(dockerStartWait)
	for time.Now().Before(deadline) {
		if connection, err := net.Dial("unix", dockerSocket); err == nil {
			connection.Close()
			return nil
		}
		select {
		case <-ended:
			return errors.New("the engine ended as it started")
		case <-time.After(50 * time.Millisecond):
		}
	}
	syscall.Kill(pid, syscall.SIGTERM)
	return errors.New("the engine did not start")
}

// devNull returns /dev/null, opened once and kept open, or standard error if it cannot be had.
var devNull = sync.OnceValue(func() *os.File {
	file, err := os.OpenFile("/dev/null", os.O_RDWR, 0)
	if err != nil {
		return os.Stderr
	}
	return file
})

// serveDocker relays each connection the worker makes to dockerPort, which `listener` listens on, to the engine.
func serveDocker(listener int) {
	for {
		connection, err := vsockAccept(listener, true)
		if err != nil {
			logf("accepting a connection to Docker: %v", err)
			time.Sleep(time.Second)
			continue
		}
		go relayDocker(connection)
	}
}

// relayDocker relays the host's connection to the engine's socket, as a command for listening.go, so that a container
// it starts is found listening. It is closed if the engine cannot be had.
func relayDocker(host *os.File) {
	commandStarted()
	defer commandEnded()
	useEngine(1)
	defer useEngine(-1)
	waitPrepared()
	if err := startEngine(); err != nil {
		logf("starting the Docker engine: %v", err)
		host.Close()
		return
	}
	engineConnection, err := net.Dial("unix", dockerSocket)
	if err != nil {
		logf("connecting to the Docker engine: %v", err)
		host.Close()
		return
	}
	splice(engineConnection.(*net.UnixConn), host)
}

// splice passes bytes both ways between a stream socket in Linux and a vsock connection to the host until both ends
// have ended, each end of one ending the same of the other.
func splice(guest *net.UnixConn, host *os.File) {
	sent := make(chan struct{})
	go func() {
		io.Copy(host, guest)
		closeWrite(host)
		close(sent)
	}()
	io.Copy(guest, host)
	guest.CloseWrite()
	<-sent
	guest.Close()
	host.Close()
}

// watchContainers sends Containers with `send` whenever whether a container runs changes, and counts running
// containers as a command for listening.go, so that the ports they publish are found.
func watchContainers(send func(kind uint32, payload []byte) error) {
	if err := os.MkdirAll(dockerCgroup, 0o755); err != nil {
		logf("making Docker's control group: %v", err)
		return
	}
	watcher, err := syscall.InotifyInit1(syscall.IN_CLOEXEC)
	if err != nil {
		logf("watching containers: %v", err)
		return
	}
	events := dockerCgroup + "/cgroup.events"
	if _, err := syscall.InotifyAddWatch(watcher, events, syscall.IN_MODIFY); err != nil {
		logf("watching containers: %v", err)
		return
	}
	running := false
	buffer := make([]byte, 4096)
	for {
		now := populated(events)
		if now != running {
			running = now
			flag := uint32(0)
			if running {
				flag = 1
				commandStarted()
			} else {
				commandEnded()
			}
			containersRunning(running)
			if err := send(messageContainers, u32Bytes(flag)); err != nil {
				logf("telling the worker: %v", err)
			}
		}
		if _, err := syscall.Read(watcher, buffer); err != nil && err != syscall.EINTR {
			logf("watching containers: %v", err)
			return
		}
	}
}

// populated reads whether a control group holds a process from its cgroup.events.
func populated(events string) bool {
	contents, err := os.ReadFile(events)
	if err != nil {
		return false
	}
	for line := range strings.SplitSeq(string(contents), "\n") {
		if value, found := strings.CutPrefix(line, "populated "); found {
			return value == "1"
		}
	}
	return false
}

// forContainerNames says whether a connection or datagram was sent to where containers ask for names.
func forContainerNames(destination netip.AddrPort) bool {
	return destination.Addr().Unmap() == containerNames.Addr() && destination.Port() == containerNames.Port()
}
