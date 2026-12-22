package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"time"

	"tailscale.com/client/local"
	"tailscale.com/ipn"
	"tailscale.com/tailcfg"
	"tailscale.com/util/desktopbar"
	"tailscale.com/util/desktopfiles"
)

// The most files that have arrived, or are done being sent, that the menu lists.
const mostFinished = 3

// The longest name of a file the menu shows whole, in characters.
const longestName = 40

// send asks for a file with the system's dialog and sends it to a device.
func (b *barItem) send(ctx context.Context, lc *local.Client, device tailcfg.StableNodeID) {
	status, err := lc.Status(ctx)
	if err != nil {
		b.logf("sending a file: %v", err)
		return
	}
	name := ""
	for _, peer := range status.Peer {
		if peer.ID == device {
			name = nameOf(peer)
		}
	}
	if name == "" {
		b.logf("sending a file: the device is no longer in the tailnet")
		return
	}

	path, err := desktopfiles.Choose("Send File to " + name)
	if errors.Is(err, desktopfiles.ErrCanceled) {
		return
	}
	if err != nil {
		b.logf("sending a file: %v", err)
		return
	}

	transfer := b.files.start(filepath.Base(path), name)
	b.wake()
	err = b.push(ctx, lc, device, path, transfer)
	if err != nil {
		b.logf("sending a file to %s: %v", name, err)
	}
	b.files.finish(transfer, err)
	b.wake()
}

func (b *barItem) push(ctx context.Context, lc *local.Client, device tailcfg.StableNodeID, path string, transfer *transfer) error {
	file, err := os.Open(path)
	if err != nil {
		return err
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil {
		return err
	}
	return lc.PushFile(ctx, device, info.Size(), filepath.Base(path), &sentReader{file, func(read int) {
		b.files.sent(transfer, int64(read), info.Size())
		b.wake()
	}})
}

// sentReader tells sent of each part of a file as it is read to be sent.
type sentReader struct {
	io.Reader
	sent func(int)
}

func (r *sentReader) Read(p []byte) (int, error) {
	n, err := r.Reader.Read(p)
	if n > 0 {
		r.sent(n)
	}
	return n, err
}

// transfers are the files the menu says something of: those on their way to
// other devices from the menu, and the last few that arrived either way.
type transfers struct {
	mu     sync.Mutex
	listed []*transfer // oldest first
}

type transfer struct {
	name     string
	device   string    // the one it is sent to, or "" for a file received
	started  time.Time // for a file received, when the daemon says it began
	finished bool
	err      error
	percent  int64
	read     int64
}

func (t *transfers) start(name, device string) *transfer {
	t.mu.Lock()
	defer t.mu.Unlock()
	started := &transfer{name: name, device: device}
	t.listed = append(t.listed, started)
	return started
}

func (t *transfers) sent(file *transfer, read, size int64) {
	t.mu.Lock()
	defer t.mu.Unlock()
	file.read += read
	file.percent = min(100*file.read/max(size, 1), 100)
}

func (t *transfers) finish(file *transfer, err error) {
	t.mu.Lock()
	defer t.mu.Unlock()
	file.finished, file.err = true, err
	// It is the newest to finish, whenever it began.
	t.listed = append(slices.DeleteFunc(t.listed, func(each *transfer) bool { return each == file }), file)
	t.trim()
}

// received takes the files the daemon says are arriving, and lists those that
// have. One may be named more than once.
func (t *transfers) received(files []ipn.PartialFile) {
	t.mu.Lock()
	defer t.mu.Unlock()
	for _, file := range files {
		if !file.Done || file.FinalPath == "" {
			continue
		}
		name := filepath.Base(file.FinalPath)
		if slices.ContainsFunc(t.listed, func(each *transfer) bool {
			return each.device == "" && each.name == name && each.started.Equal(file.Started)
		}) {
			continue
		}
		t.listed = append(t.listed, &transfer{name: name, started: file.Started, finished: true})
	}
	t.trim()
}

// trim forgets the oldest files past mostFinished. t.mu is held.
func (t *transfers) trim() {
	finished := 0
	for _, file := range t.listed {
		if file.finished {
			finished++
		}
	}
	for finished > mostFinished {
		oldest := slices.IndexFunc(t.listed, func(file *transfer) bool { return file.finished })
		t.listed = slices.Delete(t.listed, oldest, oldest+1)
		finished--
	}
}

// entries are the menu's lines for the files, newest first.
func (t *transfers) entries() (entries []desktopbar.Entry) {
	t.mu.Lock()
	defer t.mu.Unlock()
	for i, file := range slices.Backward(t.listed) {
		name := shortened(file.name)
		entry := note(fmt.Sprintf("file-%d", i), "")
		switch {
		case !file.finished:
			entry.Label = fmt.Sprintf("Sending %s to %s", name, file.device)
			// As wide from the start as it will be, since an open menu keeps its
			// width. A figure space is as wide as a digit.
			entry.Detail = strings.ReplaceAll(fmt.Sprintf("%3d%%", file.percent), " ", "\u2007")
		case file.err != nil:
			entry.Label = fmt.Sprintf("Could not send %s to %s", name, file.device)
		case file.device != "":
			entry.Label = fmt.Sprintf("Sent %s to %s", name, file.device)
		default:
			entry.Label = "Received " + name
			entry.Detail = "Downloads"
		}
		entries = append(entries, entry)
	}
	return entries
}

// shortened is a file's name with its middle left out where it is long, which
// keeps its extension.
func shortened(name string) string {
	letters := []rune(name)
	if len(letters) <= longestName {
		return name
	}
	const end = 12
	return string(letters[:longestName-end-1]) + "…" + string(letters[len(letters)-end:])
}
