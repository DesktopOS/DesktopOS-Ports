package main

// Programs that run something as root with pkexec: pkexec asks polkit's daemon over the system bus, and environments,
// which no init system starts, have neither. This program, run as pkexec, which it is at /usr/local/bin/pkexec in
// each environment that has nothing there, runs it with the environment's sudo instead, as sudo's rules allow: for
// the user, anything without a password (/etc/sudoers.d/desktop). See services/vms.md#environments in DesktopOS.

import (
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"syscall"
)

const (
	// What every environment has mounted, with the agent in it as pkexec.
	programsDirectory = "/run/desktop/programs"
	elevatorName      = "pkexec"
	elevatorProgram   = programsDirectory + "/" + elevatorName

	// Where programs find it, ahead of an environment's own, which asks polkit.
	elevatorLink = "/usr/local/bin/" + elevatorName
	sudoProgram  = "/usr/bin/sudo"

	// pkexec's exit status when it does not run the program.
	elevatorFailed = 127

	elevatorUsage = "usage: pkexec [--user USER] [PROGRAM [ARGUMENT...]]\n" +
		"  run PROGRAM, or USER's shell, with sudo\n" +
		"  --user USER  run it as USER (root)"
)

// Whether elevatorProgram is there for environments to link to.
var elevatorServed bool

// serveElevator puts the agent at elevatorProgram.
func serveElevator() {
	err := func() error {
		if err := os.MkdirAll(programsDirectory, 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(elevatorProgram, nil, 0o755); err != nil {
			return err
		}
		return syscall.Mount(agentProgram, elevatorProgram, "", syscall.MS_BIND, "")
	}()
	if err != nil {
		logf("pkexec will not run programs: %v", err)
		return
	}
	elevatorServed = true
}

// linkElevator makes the agent what an environment's programs find as pkexec, unless it has one there already.
func linkElevator(root string) {
	if !elevatorServed {
		return
	}
	link, err := insideRoot(root, elevatorLink, false)
	if err != nil {
		return
	}
	if err := os.Symlink(elevatorProgram, link); err != nil && !os.IsExist(err) {
		logf("linking %s: %v", link, err)
	}
}

// elevate is pkexec: it takes pkexec's options as pkexec does, up to the first argument that is not one, finds the
// program on the caller's PATH, and runs it with sudo. It returns only where it does not.
func elevate(arguments []string) int {
	user := "root"
options:
	for len(arguments) > 0 {
		switch arguments[0] {
		case "--user", "-u":
			if len(arguments) < 2 {
				fmt.Fprintln(os.Stderr, elevatorUsage)
				return elevatorFailed
			}
			user = arguments[1]
			arguments = arguments[1:]
		case "--help":
			fmt.Println(elevatorUsage)
			return 0
		case "--version":
			fmt.Println("pkexec, with sudo")
			return 0
		// sudo keeps the working directory, and asks for a password, where it asks, in the terminal.
		case "--keep-cwd", "--disable-internal-agent":
		default:
			break options
		}
		arguments = arguments[1:]
	}
	if information, err := os.Stat(sudoProgram); err != nil || !information.Mode().IsRegular() {
		fmt.Fprintln(os.Stderr, "pkexec: this environment has no sudo")
		return elevatorFailed
	}
	sudo := []string{sudoProgram, "--user=" + user}
	if len(arguments) == 0 {
		sudo = append(sudo, "--login")
	} else {
		program, err := lookPath("/", arguments[0], os.Environ())
		if err == nil {
			program, err = filepath.Abs(program)
		}
		if err != nil {
			fmt.Fprintf(os.Stderr, "pkexec: %s: not found\n", arguments[0])
			return elevatorFailed
		}
		// Which programs that run themselves again as root read to find who ran them.
		sudo = append(sudo, "PKEXEC_UID="+strconv.Itoa(os.Getuid()), "--", program)
		sudo = append(sudo, arguments[1:]...)
	}
	err := syscall.Exec(sudoProgram, sudo, os.Environ())
	fmt.Fprintf(os.Stderr, "pkexec: could not run sudo: %v\n", err)
	return elevatorFailed
}
