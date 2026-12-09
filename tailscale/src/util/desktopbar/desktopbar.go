// Package desktopbar puts the program's item on DesktopOS's bar: an icon whose
// menus the program describes and the Shell draws.
package desktopbar

/*
#cgo CXXFLAGS: -std=c++23
#cgo pkg-config: base-cpp bar capnp-baritem capnp-window
#include "desktopbar.h"
#include <stdlib.h>
*/
import "C"

import (
	"errors"
	"fmt"
	"syscall"
	"unsafe"
)

// Kind is what an entry is.
type Kind int

const (
	// Action is an entry that Next returns when it is chosen.
	Action Kind = C.kDesktopBarAction
	// Separator is a rule between entries.
	Separator Kind = C.kDesktopBarSeparator
	// Submenu opens the item's menu that Value names in place of this one.
	Submenu Kind = C.kDesktopBarMenu
	// Copy has the Shell put Value on the clipboard.
	Copy Kind = C.kDesktopBarCopy
	// Link has the Shell open Value, a URL.
	Link Kind = C.kDesktopBarLink
)

// Mark is what an entry shows beside its label.
type Mark int

const (
	NoMark Mark = C.kDesktopBarNoMark
	Check  Mark = C.kDesktopBarCheck
	Radio  Mark = C.kDesktopBarRadio
)

// Entry is a row of a menu. A disabled Action that says something, as a
// status line does, is a note.
type Entry struct {
	Kind     Kind
	ID       string
	Label    string
	Detail   string // at the right of the row
	Value    string
	Disabled bool
	Mark     Mark
}

// Menu is one of the item's menus. The first is the one its icon opens.
type Menu struct {
	ID      string
	Entries []Entry
}

// State is what the item shows.
type State struct {
	Name    string // names the icon rather than being drawn
	Tooltip string
	Icon    string // a picture of the bundle's icon set
	Menus   []Menu
}

// Start puts the item on the bar, showing nothing until Publish. It fails with
// [syscall.EACCES] for a program not given windows:bar. Call it once.
func Start() error {
	if code := C.desktopBarStart(); code != 0 {
		return fmt.Errorf("putting an item on the bar: %w", syscall.Errno(code))
	}
	return nil
}

// Publish has the item show s from now on.
func Publish(s State) {
	var held []unsafe.Pointer
	defer func() {
		for _, p := range held {
			C.free(p)
		}
	}()
	text := func(v string) *C.char {
		p := C.CString(v)
		held = append(held, unsafe.Pointer(p))
		return p
	}
	array := func(count int, size C.size_t) unsafe.Pointer {
		if count == 0 {
			return nil
		}
		p := C.calloc(C.size_t(count), size)
		held = append(held, p)
		return p
	}

	menus := unsafe.Slice((*C.DesktopBarMenu)(array(len(s.Menus), C.sizeof_DesktopBarMenu)), len(s.Menus))
	for i, menu := range s.Menus {
		entries := unsafe.Slice((*C.DesktopBarEntry)(array(len(menu.Entries), C.sizeof_DesktopBarEntry)), len(menu.Entries))
		for j, e := range menu.Entries {
			entries[j] = C.DesktopBarEntry{
				kind:       C.int(e.Kind),
				identifier: text(e.ID),
				label:      text(e.Label),
				detail:     text(e.Detail),
				value:      text(e.Value),
				enabled:    C.bool(!e.Disabled),
				mark:       C.int(e.Mark),
			}
		}
		menus[i] = C.DesktopBarMenu{
			identifier: text(menu.ID),
			entries:    unsafe.SliceData(entries),
			count:      C.size_t(len(entries)),
		}
	}
	state := C.DesktopBarState{
		name:    text(s.Name),
		tooltip: text(s.Tooltip),
		icon:    text(s.Icon),
		menus:   unsafe.SliceData(menus),
		count:   C.size_t(len(menus)),
	}
	C.desktopBarPublish(&state)
}

var errLong = errors.New("an entry's identifier is too long")

// Next waits until an Action entry is chosen, and returns its ID.
func Next() (string, error) {
	var entry [256]C.char
	length := C.desktopBarNext(&entry[0], C.size_t(len(entry)))
	if length < 0 {
		return "", errLong
	}
	return C.GoStringN(&entry[0], C.int(length)), nil
}
