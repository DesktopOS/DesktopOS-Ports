package main

import (
	"context"
	"errors"
	"sync"

	"tailscale.com/ipn"
	"tailscale.com/ipn/ipnext"
	"tailscale.com/net/desktopnet"
	"tailscale.com/types/logger"
)

const signInName = "desktopos-signin"

func init() {
	ipnext.RegisterExtension(signInName, func(logf logger.Logf, backend ipnext.SafeBackend) (ipnext.Extension, error) {
		login, ok := backend.(interface {
			StartSignIn(context.Context) error
		})
		if !ok {
			return nil, errors.New("the backend cannot start signing in")
		}
		return &signIn{
			logf:    logger.WithPrefix(logf, signInName+": "),
			login:   login.StartSignIn,
			changed: make(chan struct{}, 1),
			done:    make(chan struct{}),
		}, nil
	})
}

// signIn gives the network service the page a person signs in on, which Settings
// opens for them. Turning Tailscale on there is what asks for it, so as a tunnel
// provider the daemon starts signing in by itself, where others wait for
// "tailscale up". It does not if it was given an auth key since it started.
type signIn struct {
	logf    logger.Logf
	login   func(context.Context) error
	changed chan struct{} // has a message when a field below is another
	done    chan struct{}

	mu    sync.Mutex
	state ipn.State
	ask   bool // the state became NeedsLogin, and run has not seen it
	page  string
}

func (s *signIn) Name() string { return signInName }

func (s *signIn) Init(host ipnext.Host) error {
	host.Hooks().BackendStateChange.Add(s.onState)
	host.Hooks().MutateNotifyLocked.Add(s.onNotify)
	go s.run()
	return nil
}

func (s *signIn) Shutdown() error {
	close(s.done)
	return nil
}

// onState and onNotify are called with the backend locked, so run does the
// rest.
func (s *signIn) onState(state ipn.State) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if state == ipn.NeedsLogin {
		s.ask = s.ask || s.state != state
	} else {
		s.ask, s.page = false, ""
	}
	s.state = state
	s.wake()
}

// onNotify sees the page whichever client the message is for, as it may be the
// command's alone. The page may come just before the state that needs it. A
// page that comes while Tailscale is connected is for something else.
func (s *signIn) onNotify(n *ipn.Notify) {
	if n.BrowseToURL == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.state != ipn.Running {
		s.page = *n.BrowseToURL
		s.wake()
	}
}

func (s *signIn) wake() {
	select {
	case s.changed <- struct{}{}:
	default:
	}
}

func (s *signIn) run() {
	told := ""
	for {
		select {
		case <-s.done:
			return
		case <-s.changed:
		}
		tunnel := desktopnet.Opened()
		if tunnel == nil {
			continue
		}

		s.mu.Lock()
		ask, page := s.ask, s.page
		s.ask = false
		if s.state != ipn.NeedsLogin {
			page = ""
		}
		s.mu.Unlock()
		if ask && page == "" {
			if err := s.login(context.Background()); err != nil {
				s.logf("starting to sign in: %v", err)
			}
		}
		if page != told {
			if err := tunnel.SignIn(page); err != nil {
				s.logf("giving the system the sign-in page: %v", err)
			}
			told = page
		}
	}
}
