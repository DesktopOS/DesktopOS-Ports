package main

import "testing"

func TestTerminalModes(t *testing.T) {
	for _, test := range []struct {
		written []string
		setting string
	}{
		{nil, ""},
		{[]string{"plain \x1b[1mtext\x1b[0m"}, ""},
		// Only what differs from a terminal no program has changed, the alternate screen first.
		{[]string{"\x1b[?25l\x1b[?2004h\x1b[?1049h"}, "\x1b[?1049h\x1b[?25l\x1b[?2004h"},
		{[]string{"\x1b[?25l", "text", "\x1b[?25h"}, ""},
		// Several at once, and in pieces.
		{[]string{"\x1b[?1000;10", "06h", "\x1b", "[", "?", "1000l"}, "\x1b[?1006h"},
		{[]string{"\x1b\x1b[?7l"}, "\x1b[?7l"},
		// A picture's, and a query, change nothing.
		{[]string{"\x1b[?2026h\x1b[?25$p\x1b[?1h"}, "\x1b[?1h"},
		{[]string{"\x1b[?1049h\x1bc"}, ""},
	} {
		var modes terminalModes
		for _, written := range test.written {
			modes.write([]byte(written))
		}
		if setting := string(modes.setting()); setting != test.setting {
			t.Errorf("after %q: %q, not %q", test.written, setting, test.setting)
		}
	}
}
