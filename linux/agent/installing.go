package main

// How a session readies the environment its command runs in: installing it, after asking the person on a terminal
// unless the command said to install it, with its progress shown, and preparing it.

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"syscall"
)

// obtain readies an environment for a command. It says why it cannot, and exits, if it cannot.
func (s *session) obtain(e *environment, shown, named string, install bool, user account) bool {
	e.lock.Lock()
	defer e.lock.Unlock()
	if !e.installed() {
		if !diskMounted {
			s.refuse(fmt.Sprintf("Could not install %s: Linux has no disk.", shown))
			return false
		}
		if !install && !s.terminal {
			option := ""
			if named != "" {
				option = " --environment " + named
			}
			s.refuse(fmt.Sprintf("%s is not installed. Download it with linux%s --install.", shown, option))
			return false
		}
		ctx, cancel := context.WithCancel(context.Background())
		defer cancel()
		stop := s.watch(cancel)
		found, err := e.resolve(ctx)
		stop()
		if err != nil {
			s.failedInstall(err, e, shown)
			return false
		}
		if !install && !s.ask(fmt.Sprintf("Download %s from %s (%s)? [Y/n] ", shown, e.reference.registryName(),
			megabytes(found.manifest.size()))) {
			s.exit(1)
			return false
		}
		shows := &progress{session: s, shown: shown}
		stop = s.watch(cancel)
		err = e.install(ctx, found, user, shows)
		stop()
		shows.finish()
		if err != nil {
			s.failedInstall(err, e, shown)
			return false
		}
	}
	if err := e.prepare(user); err != nil {
		logf("preparing %s: %v", e.reference, err)
		s.refuse(fmt.Sprintf("Could not start %s: %s.", shown, describe(err)))
		return false
	}
	return true
}

// failedInstall tells the person why an environment could not be installed, and exits: with status 130 and nothing
// said if they pressed Control-C.
func (s *session) failedInstall(err error, e *environment, shown string) {
	logf("installing %s: %v", e.reference, err)
	from := e.reference.registryName()
	var dns *net.DNSError
	var operation *net.OpError
	switch {
	case errors.Is(err, context.Canceled):
		s.exit(130)
	case errors.Is(err, errNoImage):
		s.refuse(fmt.Sprintf("%s has no image %s.", from, shown))
	case errors.Is(err, errRefused):
		s.refuse(fmt.Sprintf("%s refused access to %s.", from, shown))
	case errors.As(err, &dns) || errors.As(err, &operation) || os.IsTimeout(err):
		if reach.Load()&reachInternet == 0 && !e.reference.insecure {
			s.refuse(fmt.Sprintf("Could not download %s: Linux may not use the internet. Choose Ask Again for "+
				"Linux in Settings > Privacy. Linux asks when it next starts.", shown))
		} else {
			s.refuse(fmt.Sprintf("Could not download %s: %s cannot be reached.", shown, from))
		}
	case errors.Is(err, io.ErrUnexpectedEOF) || errors.Is(err, io.EOF):
		s.refuse(fmt.Sprintf("Could not download %s: the connection to %s ended.", shown, from))
	default:
		s.refuse(fmt.Sprintf("Could not install %s: %s.", shown, describe(err)))
	}
}

// describe gives an error as a person is told it: a system call's failure without the path it was for.
func describe(err error) string {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		return errno.Error()
	}
	return err.Error()
}

// megabytes gives a size in megabytes, at least one.
func megabytes(size int64) string {
	return fmt.Sprintf("%d MB", max(1, (size+500_000)/1_000_000))
}

// Installing's progress. On a terminal, a line shows how much has arrived and then that the environment is being
// set up, and is cleared at the end. Otherwise one line says what is downloaded.
type progress struct {
	session *session
	shown   string
	// The whole megabytes the line shows.
	shownMB int64
	said    bool
}

func (p *progress) downloaded(done, total int64) {
	if !p.session.terminal {
		if !p.said {
			p.session.say(fmt.Sprintf("Downloading %s (%s)\n", p.shown, megabytes(total)))
		}
		p.said = true
		return
	}
	if p.said && done/1_000_000 == p.shownMB {
		return
	}
	p.said, p.shownMB = true, done/1_000_000
	p.session.say(fmt.Sprintf("\r\x1b[KDownloading %s: %d of %s", p.shown, p.shownMB, megabytes(total)))
}

func (p *progress) settingUp() {
	if p.session.terminal {
		p.session.say(fmt.Sprintf("\r\x1b[KSetting up %s", p.shown))
	}
}

func (p *progress) warn(text string) {
	if p.session.terminal {
		text = "\r\x1b[K" + text
	}
	p.session.say(text + "\n")
}

func (p *progress) finish() {
	if p.session.terminal {
		p.session.say("\r\x1b[K")
	}
}

// watch takes what the monitor sends while the session readies its environment, until the function it returns is
// called. Control-C on a terminal, or the connection ending, cancels; a resize changes the size the command starts
// with; and input is kept for the command.
func (s *session) watch(cancel func()) func() {
	done, finished := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(finished)
		for {
			select {
			case <-done:
				return
			case received, open := <-s.incoming:
				if !open {
					cancel()
					return
				}
				switch received.kind {
				case messageResize:
					s.resized(received)
				case messageInput:
					if s.terminal && bytes.IndexByte(received.payload, 3) >= 0 {
						cancel()
					} else {
						s.early = append(s.early, received)
					}
				case messageInputEnd:
					s.early = append(s.early, received)
				}
			}
		}
	}()
	return func() {
		close(done)
		<-finished
	}
}

func (s *session) resized(received message) {
	body := fields{bytes: received.payload}
	rows, columns := body.u16(), body.u16()
	if !body.failed {
		s.rows, s.columns = rows, columns
	}
}

// ask asks the person a question on the terminal, and says whether they answered yes: Y or Return, as against N,
// Control-C or Control-D. Other keys are ignored.
func (s *session) ask(question string) bool {
	s.say(question)
	for received := range s.incoming {
		switch received.kind {
		case messageResize:
			s.resized(received)
		case messageInputEnd:
			s.say("\n")
			return false
		case messageInput:
			for _, key := range received.payload {
				switch key {
				case 'y', 'Y', '\r', '\n':
					s.say("y\n")
					return true
				case 'n', 'N', 3, 4:
					s.say("n\n")
					return false
				}
			}
		}
	}
	return false
}
