// Package desktopfiles asks a person for a file with DesktopOS's file dialog,
// which is how a program is given one it does not otherwise see.
package desktopfiles

/*
#cgo CXXFLAGS: -std=c++23
#cgo pkg-config: base-cpp capnp-open capnp-window
#include "desktopfiles.h"
#include <stdlib.h>
*/
import "C"

import (
	"errors"
	"fmt"
	"syscall"
	"unsafe"
)

// ErrCanceled is what [Choose] returns once the dialog is closed with no file
// chosen.
var ErrCanceled = errors.New("no file was chosen")

// Choose shows an open dialog with title as its caption, and waits for the
// file a person chooses, which the program may read from then on.
func Choose(title string) (path string, err error) {
	ctitle := C.CString(title)
	defer C.free(unsafe.Pointer(ctitle))
	var chosen [4096]C.char
	switch code := syscall.Errno(C.desktopFilesChoose(ctitle, &chosen[0], C.size_t(len(chosen)))); code {
	case 0:
		return C.GoString(&chosen[0]), nil
	case syscall.ECANCELED:
		return "", ErrCanceled
	default:
		return "", fmt.Errorf("asking for a file: %w", code)
	}
}
