package main

// Links and files that Linux's programs open with the host's: this program, run as xdg-open in any environment, asks
// the agent on linksSocket, which asks the worker. A host that has no program for one, or does not have the file,
// leaves it to the environment's own xdg-open. See services/vms/bridge.md in DesktopOS.

import (
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	// What every environment has mounted.
	linksDirectory = "/run/desktop/links"
	openerName     = "xdg-open"
	openerProgram  = linksDirectory + "/" + openerName
	linksSocket    = linksDirectory + "/socket"

	// Where programs find it, ahead of an environment's own.
	openerLink = "/usr/local/bin/" + openerName
	ownOpener  = "/usr/bin/" + openerName

	// How long a program waits to hear whether the host opened what it asked for, which a person may be asked about.
	linkPatience = 5 * time.Minute

	mostLink = 32 << 10
)

// What has been asked of the worker and not answered, by the number it was asked as.
var links = struct {
	sync.Mutex
	asked   map[uint32]chan bool
	next    uint32
	serving bool
}{asked: map[uint32]chan bool{}}

// serveLinks puts the opener where environments find it, and answers it.
func serveLinks() {
	err := func() error {
		if err := os.MkdirAll(linksDirectory, 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(openerProgram, nil, 0o755); err != nil {
			return err
		}
		if err := syscall.Mount(agentProgram, openerProgram, "", syscall.MS_BIND, ""); err != nil {
			return err
		}
		listener, err := net.Listen("unix", linksSocket)
		if err != nil {
			return err
		}
		if err := os.Chmod(linksSocket, 0o666); err != nil {
			return err
		}
		go func() {
			for {
				connection, err := listener.Accept()
				if err != nil {
					logf("accepting a link to open: %v", err)
					time.Sleep(time.Second)
					continue
				}
				go answerLink(connection)
			}
		}()
		return nil
	}()
	if err != nil {
		logf("links will not open on the host: %v", err)
		return
	}
	links.serving = true
}

// answerLink asks the worker to open what comes on a connection, and answers with a byte, 1 if it did.
func answerLink(connection net.Conn) {
	defer connection.Close()
	link, err := io.ReadAll(io.LimitReader(connection, mostLink))
	if err != nil || len(link) == 0 {
		return
	}
	opened := make(chan bool, 1)
	links.Lock()
	links.next++
	request := links.next
	links.asked[request] = opened
	links.Unlock()
	defer func() {
		links.Lock()
		delete(links.asked, request)
		links.Unlock()
	}()
	if err := send(messageOpenLink, append(u32Bytes(request), textBytes(string(link))...)); err != nil {
		return
	}
	select {
	case did := <-opened:
		if did {
			connection.Write([]byte{1})
		}
	case <-time.After(linkPatience):
	}
}

// linkOpened passes on the worker's answer.
func linkOpened(request uint32, opened bool) {
	links.Lock()
	defer links.Unlock()
	if waiting := links.asked[request]; waiting != nil {
		delete(links.asked, request)
		waiting <- opened
	}
}

// linkOpener makes the opener what an environment's programs find as xdg-open, unless it has one there already.
func linkOpener(root string) {
	if !links.serving {
		return
	}
	link, err := insideRoot(root, openerLink, false)
	if err != nil {
		return
	}
	if err := os.Symlink(openerProgram, link); err != nil && !errors.Is(err, os.ErrExist) {
		logf("linking %s: %v", link, err)
	}
}

var schemePattern = regexp.MustCompile(`^[A-Za-z][A-Za-z0-9+.-]*:`)

// openLink is the opener: it opens one file or address, and returns what xdg-open's exit status would be.
func openLink(arguments []string) int {
	if len(arguments) != 1 || strings.HasPrefix(arguments[0], "-") {
		fmt.Fprintln(os.Stderr, "usage: xdg-open FILE|URL\n  open a file, folder or address with this computer's program for it")
		return 1
	}
	link := arguments[0]
	if _, err := os.Stat(link); err == nil || !schemePattern.MatchString(link) {
		whole, err := filepath.Abs(link)
		if err == nil {
			whole, err = filepath.EvalSymlinks(whole)
		}
		if err != nil {
			fmt.Fprintf(os.Stderr, "xdg-open: %s: no such file\n", link)
			return 2
		}
		link = whole
	}
	if askAgent(link) {
		return 0
	}
	if information, err := os.Stat(ownOpener); err == nil && information.Mode().IsRegular() {
		// Which would otherwise come back here.
		os.Unsetenv("BROWSER")
		syscall.Exec(ownOpener, append([]string{ownOpener}, arguments...), os.Environ())
	}
	fmt.Fprintf(os.Stderr, "xdg-open: nothing opens %s\n", arguments[0])
	return 4
}

func askAgent(link string) bool {
	connection, err := net.DialUnix("unix", nil, &net.UnixAddr{Name: linksSocket, Net: "unix"})
	if err != nil {
		return false
	}
	defer connection.Close()
	if _, err := connection.Write([]byte(link)); err != nil || connection.CloseWrite() != nil {
		return false
	}
	answer := make([]byte, 1)
	count, _ := connection.Read(answer)
	return count == 1 && answer[0] == 1
}
