package main

// Windows and sound: what a desktop's session gives programs, for every environment. Programs find its sockets in
// runtimeDirectory and, X11's, in displaysDirectory, which each environment has mounted. The agent listens on them, and
// starts what serves them when a program first connects: the window bridge, whose windows are DesktopOS's, and which
// runs Xwayland for X11 programs; the bus programs speak to each other and the desktop on; and the sound server. They
// are Debian's programs, but for the bridge, and run as the user in sessionRoot, a root of their own in the image. See
// services/vms/bridge.md in DesktopOS, and ../../linux-windows/README.md.

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

const (
	sessionRoot       = "/usr/lib/desktop/session"
	runtimeDirectory  = "/run/user/1000"
	displaysDirectory = "/tmp/.X11-unix"

	// This program, which runs each of the session's programs as `activate` says.
	agentProgram    = "/usr/lib/desktop/agent"
	activateCommand = "activate"

	// The priority the sound server may take for its threads, as a system's rtkit would give them: what PipeWire asks
	// for, and what its limit on being nice is for a niceness of -11.
	soundPriority = 88
	soundNiceness = 31

	// How long a service that ends at once waits before it can be started again.
	serviceRest = time.Second
)

// One program of a service, and the sockets it serves, which it finds as systemd gives them.
type serviceProgram struct {
	arguments []string
	sockets   []serviceSocket
	// Whether it draws.
	graphics bool
}

type serviceSocket struct {
	// Its name in LISTEN_FDNAMES, and where it is. A path that begins with a zero byte is abstract.
	name, path string
}

// What each service runs. All of its programs start when anything connects to one of its sockets, and when one ends the
// others are ended too.
var services = []struct {
	name     string
	programs []serviceProgram
}{
	{"the window bridge", []serviceProgram{{
		arguments: []string{"/usr/bin/desktop-windows"},
		sockets: []serviceSocket{
			{"wayland", runtimeDirectory + "/wayland-0"},
			{"x11", displaysDirectory + "/X0"},
			{"x11-abstract", "\x00" + displaysDirectory + "/X0"},
		},
		graphics: true,
	}}},
	{"the bus", []serviceProgram{{
		arguments: []string{"/usr/bin/dbus-daemon", "--session", "--nofork", "--nopidfile", "--address=systemd:"},
		sockets:   []serviceSocket{{"bus", runtimeDirectory + "/bus"}},
	}}},
	{"the sound server", []serviceProgram{
		{
			arguments: []string{"/usr/bin/pipewire"},
			sockets:   []serviceSocket{{"pipewire", runtimeDirectory + "/pipewire-0"}},
		},
		// Connects programs' sound to the device, and no more.
		{arguments: []string{"/usr/bin/wireplumber", "--profile", "policy"}},
		{
			arguments: []string{"/usr/bin/pipewire-pulse"},
			sockets:   []serviceSocket{{"pulse", runtimeDirectory + "/pulse/native"}},
		},
	}},
}

// What programs are told, in any environment, so that they find the session and use it as a desktop's.
var windowVariables = []string{
	"XDG_RUNTIME_DIR=" + runtimeDirectory,
	"XDG_SESSION_TYPE=wayland",
	"XDG_CURRENT_DESKTOP=DesktopOS",
	"WAYLAND_DISPLAY=wayland-0",
	"DISPLAY=:0",
	"DBUS_SESSION_BUS_ADDRESS=unix:path=" + runtimeDirectory + "/bus",
	// What a program asks to come forward with, itself or the instance of it that runs already: the bridge's
	// standing token (STANDING_TOKEN in linux-windows/src/xdg.c), by its name and GTK 3's for it. The host decides
	// whether it does.
	"XDG_ACTIVATION_TOKEN=desktop",
	"DESKTOP_STARTUP_ID=desktop",
	// The host's file dialog in place of each toolkit's own.
	"GTK_USE_PORTAL=1",
	"GDK_DEBUG=portals",
	"QT_QPA_PLATFORMTHEME=xdgdesktopportal",
	// GTK sends notifications to the bridge itself rather than through the portal, which has none.
	"GNOTIFICATION_BACKEND=freedesktop",
	// Wayland, where it is the program's to choose.
	"ELECTRON_OZONE_PLATFORM_HINT=auto",
	// GTK 3's dark theme, after what programs look in without it.
	"XDG_DATA_DIRS=/usr/local/share:/usr/share:" + sharedData,
	// There is nothing to describe windows to.
	"GTK_A11Y=none",
	"NO_AT_BRIDGE=1",
}

// What every environment's programs find beside their own data, and the theme in it. The settings portal names
// Adwaita-dark for a dark color scheme, which GTK 4 has built in and GTK 3 looks for as files, though it has the
// style itself.
const (
	sharedData    = runtimeDirectory + "/share"
	darkTheme     = sharedData + "/themes/Adwaita-dark/gtk-3.0"
	darkThemeFile = `@import url("resource:///org/gtk/libgtk/theme/Adwaita/gtk-contained-dark.css");` + "\n"
)

// Whether the image has a session, and programs are to be told of it.
var sessionServed bool

// openSoundDevices lets the user play sound, where there is a device.
func openSoundDevices() {
	nodes, _ := filepath.Glob("/dev/snd/*[0-9][cp]")
	controls, _ := filepath.Glob("/dev/snd/control*")
	for _, node := range append(append(nodes, controls...), "/dev/snd/timer") {
		if err := os.Chmod(node, 0o666); err != nil && !os.IsNotExist(err) {
			logf("opening %s to every user: %v", node, err)
		}
	}
}

// serveSession listens on the session's sockets, and starts each service when a program connects to it.
func serveSession() {
	if _, err := os.Stat(sessionRoot + "/usr"); err != nil {
		return
	}
	openSoundDevices()
	for _, directory := range []string{"/run/user", runtimeDirectory, runtimeDirectory + "/pulse", displaysDirectory} {
		if err := os.Mkdir(directory, 0o755); err != nil && !os.IsExist(err) {
			logf("making %s: %v", directory, err)
			return
		}
	}
	// A file system of its own, which environments can have mounted without the rest of /run.
	if err := syscall.Mount("tmpfs", runtimeDirectory, "tmpfs", syscall.MS_NOSUID|syscall.MS_NODEV,
		"mode=0700,uid="+strconv.Itoa(userID)+",gid="+strconv.Itoa(userID)); err != nil {
		logf("mounting %s: %v", runtimeDirectory, err)
		return
	}
	if err := os.Mkdir(runtimeDirectory+"/pulse", 0o700); err == nil {
		os.Chown(runtimeDirectory+"/pulse", userID, userID)
	}
	os.Chmod(displaysDirectory, 0o1777)
	if err := os.MkdirAll(darkTheme, 0o755); err != nil {
		logf("making %s: %v", darkTheme, err)
	} else if err := os.WriteFile(darkTheme+"/gtk.css", []byte(darkThemeFile), 0o644); err != nil {
		logf("writing GTK's dark theme: %v", err)
	}

	for _, service := range services {
		listeners := make([][]int, len(service.programs))
		for i, program := range service.programs {
			for _, socket := range program.sockets {
				listener, err := listenUnix(socket.path)
				if err != nil {
					logf("listening on %s: %v", socket.path, err)
					return
				}
				listeners[i] = append(listeners[i], listener)
			}
		}
		go runService(service.name, service.programs, listeners)
	}
	sessionServed = true
}

// listenUnix listens on a socket of the user's.
func listenUnix(path string) (int, error) {
	fd, err := syscall.Socket(syscall.AF_UNIX, syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC|syscall.SOCK_NONBLOCK, 0)
	if err != nil {
		return -1, err
	}
	// The syscall package writes an abstract address's first byte as "@".
	name := path
	if path[0] == 0 {
		name = "@" + path[1:]
	}
	if err = syscall.Bind(fd, &syscall.SockaddrUnix{Name: name}); err == nil && path[0] != 0 {
		if err = os.Chown(path, userID, userID); err == nil {
			err = os.Chmod(path, 0o666)
		}
	}
	if err == nil {
		err = syscall.Listen(fd, 128)
	}
	if err != nil {
		syscall.Close(fd)
		return -1, err
	}
	return fd, nil
}

// waitConnection waits until a program has connected to one of the sockets, and leaves the connection for who serves
// it.
func waitConnection(listeners [][]int) {
	type pollDescriptor struct {
		fd              int32
		events, revents int16
	}
	var waiting []pollDescriptor
	for _, each := range listeners {
		for _, listener := range each {
			waiting = append(waiting, pollDescriptor{fd: int32(listener), events: 1 /* POLLIN */})
		}
	}
	for {
		_, _, errno := syscall.Syscall6(syscall.SYS_PPOLL, uintptr(unsafe.Pointer(&waiting[0])), uintptr(len(waiting)),
			0, 0, 0, 0)
		if errno != syscall.EINTR {
			return
		}
	}
}

// runService starts a service each time a program connects to it while it does not run.
func runService(name string, programs []serviceProgram, listeners [][]int) {
	for {
		waitConnection(listeners)
		mountSession()
		started := time.Now()
		ended := make(chan syscall.WaitStatus, len(programs))
		var running []int
		for i, program := range programs {
			pid, status, err := startProgram(program, listeners[i])
			if err != nil {
				logf("starting %s: %v", program.arguments[0], err)
				ended <- 0
				break
			}
			running = append(running, pid)
			go func() { ended <- <-status }()
		}
		status := <-ended
		// The bridge ends itself once nothing uses it.
		if status != 0 {
			logf("%s ended (%#x)", name, status)
		}
		for _, pid := range running {
			children.signal(pid, syscall.SIGTERM)
		}
		for range len(running) - 1 {
			select {
			case <-ended:
			case <-time.After(serviceRest):
				for _, pid := range running {
					children.signal(pid, syscall.SIGKILL)
				}
			}
		}
		if status != 0 && time.Since(started) < serviceRest {
			time.Sleep(serviceRest)
		}
	}
}

// startProgram starts one of a service's programs with its sockets.
func startProgram(program serviceProgram, listeners []int) (int, chan syscall.WaitStatus, error) {
	names := make([]string, len(program.sockets))
	for i, socket := range program.sockets {
		names[i] = socket.name
	}
	environment := []string{
		"PATH=/usr/bin",
		"LANG=C.UTF-8",
		"WIREPLUMBER_DEBUG=W",
		// What they keep is gone with Linux.
		"HOME=" + runtimeDirectory,
		"XDG_RUNTIME_DIR=" + runtimeDirectory,
		"DBUS_SESSION_BUS_ADDRESS=unix:path=" + runtimeDirectory + "/bus",
		"LISTEN_FDS=" + strconv.Itoa(len(listeners)),
		"LISTEN_FDNAMES=" + strings.Join(names, ":"),
	}
	if variables := graphicsVariables(); program.graphics && variables != nil {
		nodes, _ := filepath.Glob(renderNodes)
		environment = append(append(environment, variables...), "DESKTOP_GPU="+nodes[0])
	}
	files := []uintptr{devNull().Fd(), 2, 2}
	for _, listener := range listeners {
		files = append(files, uintptr(listener))
	}
	attributes := &syscall.ProcAttr{Dir: "/", Env: environment, Files: files, Sys: &syscall.SysProcAttr{Setsid: true}}
	return children.start(func() (int, error) {
		return syscall.ForkExec(agentProgram, append([]string{agentProgram, activateCommand}, program.arguments...),
			attributes)
	})
}

// activate is the rest of startProgram, in the process it started: it becomes the program, which has to find its own
// process's ID beside its sockets, in the session's root, as the user.
func activate(arguments []string) {
	fail := func(what string, err error) {
		if err != nil {
			logf("%s for %s: %v", what, arguments[0], err)
			os.Exit(126)
		}
	}
	for limit, value := range map[int]uint64{13 /* RLIMIT_NICE */ : soundNiceness, 14 /* RLIMIT_RTPRIO */ : soundPriority} {
		fail("raising the priority it may take",
			syscall.Setrlimit(limit, &syscall.Rlimit{Cur: value, Max: value}))
	}
	fail("entering the session's root", syscall.Chroot(sessionRoot))
	fail("entering the session's root", syscall.Chdir("/"))
	fail("leaving root's groups", syscall.Setgroups([]int{userID}))
	fail("becoming the user's group", syscall.Setresgid(userID, userID, userID))
	fail("becoming the user", syscall.Setresuid(userID, userID, userID))
	environment := append(os.Environ(), "LISTEN_PID="+strconv.Itoa(os.Getpid()))
	fail("starting it", syscall.Exec(arguments[0], arguments, environment))
}

// What the session's root has mounted in it, in order.
var sessionMounts = []struct {
	target, source, kind, options string
	flags                         uintptr
}{
	{"/proc", "proc", "proc", "", syscall.MS_NOSUID | syscall.MS_NODEV | syscall.MS_NOEXEC},
	{"/sys", "/sys", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/dev", "/dev", "", "", syscall.MS_BIND | syscall.MS_REC},
	{"/tmp", "tmpfs", "tmpfs", "mode=1777", syscall.MS_NOSUID | syscall.MS_NODEV},
	{"/run", "/run", "", "", syscall.MS_BIND | syscall.MS_REC},
}

// mountSession readies the session's root, once after Linux starts.
var mountSession = sync.OnceFunc(func() {
	for _, mount := range sessionMounts {
		if err := syscall.Mount(mount.source, sessionRoot+mount.target, mount.kind, mount.flags,
			mount.options); err != nil {
			logf("mounting the session's %s: %v", mount.target, err)
		}
	}
	if graphicsVariables() != nil {
		if err := syscall.Mount(graphicsDrivers, sessionRoot+graphicsDrivers, "", syscall.MS_BIND, ""); err != nil {
			logf("mounting the GPU's drivers in the session: %v", err)
		}
	}
})
