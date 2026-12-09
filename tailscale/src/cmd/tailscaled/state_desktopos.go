package main

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"iter"
	"log"
	"maps"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"

	"tailscale.com/atomicfile"
	"tailscale.com/ipn"
	"tailscale.com/ipn/store"
	"tailscale.com/paths"
	"tailscale.com/types/logger"
	"tailscale.com/util/desktopkeys"
)

// sealedPrefix is put before the path of every state file, so that none is
// written in the clear.
const sealedPrefix = "agent:"

func init() {
	store.Register(sealedPrefix, newSealedStore)
	hookStatePrefix.Set(sealedPrefix)
}

// sealedStore is a [store.FileStore] whose file is encrypted with AES-256-GCM,
// under a secret the key agent keeps for this application.
type sealedStore struct {
	ipn.EncryptedStateStore

	path string
	aead cipher.AEAD

	mu    sync.RWMutex
	state map[ipn.StateKey][]byte
}

var _ store.ExportableStore = (*sealedStore)(nil)

// sealedFile is what the file holds, as JSON: a nonce and then the state, also
// JSON, encrypted.
type sealedFile struct {
	Sealed []byte `json:"sealed"`
}

func newSealedStore(logf logger.Logf, path string) (ipn.StateStore, error) {
	path = strings.TrimPrefix(path, sealedPrefix)
	secret, err := desktopkeys.Secret("state")
	if errors.Is(err, syscall.EACCES) {
		log.Fatalf("Only a tailscaled the system starts can keep state, as when Tailscale is turned on in Settings. Use --state=mem: to keep none.")
	}
	if err != nil {
		// The system starts the daemon again. To go on would be to go on
		// without the state, which is there.
		log.Fatal(err)
	}
	block, err := aes.NewCipher(secret[:])
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCMWithRandomNonce(block)
	if err != nil {
		return nil, err
	}

	if err := paths.MkStateDir(filepath.Dir(path)); err != nil {
		return nil, fmt.Errorf("creating state directory: %w", err)
	}
	s := &sealedStore{path: path, aead: aead, state: map[ipn.StateKey][]byte{}}
	file, err := os.ReadFile(path)
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		return nil, err
	}
	if err == nil {
		if err := s.unseal(file); err != nil {
			// The secret is another if the agent lost it, and nothing else
			// opens the file. One that is not encrypted at all did not come
			// from here, and could name any login server.
			aside := path + ".unread"
			logf("%s cannot be read, so the device has to sign in again; it is kept aside as %s: %v", path, aside, err)
			if err := os.Rename(path, aside); err != nil {
				return nil, err
			}
			s.state = map[ipn.StateKey][]byte{}
		}
	}
	s.removeUnused(logf)
	return s, nil
}

func (s *sealedStore) unseal(file []byte) error {
	var sealed sealedFile
	if err := json.Unmarshal(file, &sealed); err != nil {
		return err
	}
	if len(sealed.Sealed) == 0 {
		return errors.New("it is not encrypted")
	}
	plain, err := s.aead.Open(nil, nil, sealed.Sealed, nil)
	if err != nil {
		return err
	}
	return json.Unmarshal(plain, &s.state)
}

// removeUnused has the key agent forget the keys that the state does not name.
// They are those of a profile that was deleted, of a sign-in that was given up,
// and of a state file that is gone. Nothing else is using the agent's keys yet.
func (s *sealedStore) removeUnused(logf logger.Logf) {
	keys, err := desktopkeys.Keys()
	if err != nil {
		logf("%v", err)
		return
	}
	for _, key := range keys {
		if s.names(key) {
			continue
		}
		if err := key.Remove(); err != nil {
			logf("%v", err)
		}
	}
}

func (s *sealedStore) names(key desktopkeys.Key) bool {
	text := []byte(hex.EncodeToString(key[:]))
	for _, value := range s.state {
		if bytes.Contains(value, text) {
			return true
		}
	}
	return false
}

func (s *sealedStore) String() string { return fmt.Sprintf("sealedStore(%q)", s.path) }

// ReadState implements [ipn.StateStore].
func (s *sealedStore) ReadState(id ipn.StateKey) ([]byte, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	value, ok := s.state[id]
	if !ok {
		return nil, ipn.ErrStateNotExist
	}
	return bytes.Clone(value), nil
}

// WriteState implements [ipn.StateStore].
func (s *sealedStore) WriteState(id ipn.StateKey, value []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	state := maps.Clone(s.state)
	if value == nil {
		delete(state, id)
	} else {
		state[id] = bytes.Clone(value)
	}
	plain, err := json.Marshal(state)
	if err != nil {
		return err
	}
	file, err := json.Marshal(sealedFile{s.aead.Seal(nil, nil, plain, nil)})
	if err != nil {
		return err
	}
	if err := atomicfile.WriteFile(s.path, file, 0600); err != nil {
		return err
	}
	s.state = state
	return nil
}

// All implements [store.ExportableStore].
func (s *sealedStore) All() iter.Seq2[ipn.StateKey, []byte] {
	return func(yield func(ipn.StateKey, []byte) bool) {
		s.mu.RLock()
		defer s.mu.RUnlock()
		for id, value := range s.state {
			if !yield(id, value) {
				return
			}
		}
	}
}
