// Package desktopkeys is Tailscale's side of DesktopOS's key agent, which keeps
// a secret for an application, and makes and holds key pairs that it uses for
// that application alone.
//
// The agent keeps nothing for a program that another one started, as from a
// Terminal, and answers it [syscall.EACCES].
package desktopkeys

/*
#cgo CXXFLAGS: -std=c++23
#cgo pkg-config: base-cpp capnp-keys
#include "desktopkeys.h"
#include <stdlib.h>
*/
import "C"

import (
	"fmt"
	"syscall"
	"unsafe"
)

// Key is the public half of a key that the agent holds, which finds it there.
type Key [C.kDesktopKeySize]byte

// Secret returns the program's secret of that name. The agent makes it the
// first time.
func Secret(name string) (secret [C.kDesktopKeySize]byte, err error) {
	cname := C.CString(name)
	defer C.free(unsafe.Pointer(cname))
	if err := errorOf(C.desktopKeysSecret(cname, bytesOf(secret[:]))); err != nil {
		return secret, fmt.Errorf("asking the key agent for a secret: %w", err)
	}
	return secret, nil
}

// NewSigning makes an Ed25519 key, and NewAgreeing an X25519 key. The label
// says in the agent's list what the key is for.
func NewSigning(label string) (Key, error)  { return newKey(false, label) }
func NewAgreeing(label string) (Key, error) { return newKey(true, label) }

func newKey(agrees bool, label string) (key Key, err error) {
	clabel := C.CString(label)
	defer C.free(unsafe.Pointer(clabel))
	if err := errorOf(C.desktopKeysMake(C.bool(agrees), clabel, bytesOf(key[:]))); err != nil {
		return Key{}, fmt.Errorf("having the key agent make a key: %w", err)
	}
	return key, nil
}

// Sign returns the Ed25519 signature of data.
func (k Key) Sign(data []byte) ([]byte, error) {
	signature := make([]byte, C.kDesktopSignatureSize)
	if err := errorOf(C.desktopKeysSign(bytesOf(k[:]), bytesOf(data), C.size_t(len(data)), bytesOf(signature))); err != nil {
		return nil, fmt.Errorf("having the key agent sign: %w", err)
	}
	return signature, nil
}

// Agree returns X25519 of the key and peer, a public key.
func (k Key) Agree(peer [C.kDesktopKeySize]byte) ([]byte, error) {
	shared := make([]byte, C.kDesktopKeySize)
	if err := errorOf(C.desktopKeysAgree(bytesOf(k[:]), bytesOf(peer[:]), bytesOf(shared))); err != nil {
		return nil, fmt.Errorf("having the key agent agree on a secret: %w", err)
	}
	return shared, nil
}

// Remove has the agent forget the key.
func (k Key) Remove() error {
	if err := errorOf(C.desktopKeysRemove(bytesOf(k[:]))); err != nil {
		return fmt.Errorf("having the key agent forget a key: %w", err)
	}
	return nil
}

// Keys returns every key that the agent holds for the program.
func Keys() ([]Key, error) {
	var list [C.kDesktopMostKeys]Key
	var count C.size_t
	if err := errorOf(C.desktopKeysList(bytesOf(list[0][:]), &count)); err != nil {
		return nil, fmt.Errorf("asking the key agent for its keys: %w", err)
	}
	return list[:count], nil
}

func bytesOf(b []byte) *C.uint8_t { return (*C.uint8_t)(unsafe.SliceData(b)) }

func errorOf(code C.int) error {
	if code == 0 {
		return nil
	}
	return syscall.Errno(code)
}
