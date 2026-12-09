package key

import (
	"errors"
	"syscall"

	"go4.org/mem"
	"golang.org/x/crypto/curve25519"
	"tailscale.com/util/desktopkeys"
)

// heldHexPrefix is the prefix of the text of a private key that the key agent
// holds. The public half follows it.
const heldHexPrefix = "agentkey:"

// NewDeviceMachine returns a new machine key that the key agent holds. It is in
// this program's memory instead if the agent keeps none for the program, as for
// one started from a Terminal.
func NewDeviceMachine() (MachinePrivate, error) {
	made, err := desktopkeys.NewAgreeing("machine")
	if errors.Is(err, syscall.EACCES) {
		return NewMachine(), nil
	}
	if err != nil {
		return MachinePrivate{}, err
	}
	return MachinePrivate{k: made, held: true}, nil
}

// NewDeviceTL is [NewDeviceMachine] for a tailnet-lock key.
func NewDeviceTL() (TLPrivate, error) {
	made, err := desktopkeys.NewSigning("tailnet-lock")
	if errors.Is(err, syscall.EACCES) {
		return NewTLPrivate(), nil
	}
	if err != nil {
		return TLPrivate{}, err
	}
	ret := TLPrivate{held: true}
	copy(ret.public(), made[:])
	return ret, nil
}

// X25519 returns what k and p agree on.
func (k MachinePrivate) X25519(p MachinePublic) ([]byte, error) {
	if k.held {
		return desktopkeys.Key(k.k).Agree(p.k)
	}
	return curve25519.X25519(k.k[:], p.k[:])
}

// mustHave panics if k is not here to be used as bytes. What a held key has for
// them is its public half, which anyone may know.
func (k MachinePrivate) mustHave() {
	if k.held {
		panic("the key agent holds this MachinePrivate")
	}
}

// public returns the public half of k, in place.
func (k *TLPrivate) public() []byte { return k.k[len(k.k)-len(desktopkeys.Key{}):] }

func (k TLPrivate) signHeld(data []byte) ([]byte, error) {
	return desktopkeys.Key(k.public()).Sign(data)
}

// parseHeld parses the text of a held key into public, and reports whether it
// was that.
func parseHeld(public, text []byte) (held bool, err error) {
	if !mem.HasPrefix(mem.B(text), mem.S(heldHexPrefix)) {
		return false, nil
	}
	return true, parseHex(public, mem.B(text), mem.S(heldHexPrefix))
}
