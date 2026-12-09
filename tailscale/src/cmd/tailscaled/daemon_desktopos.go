package main

import (
	"bytes"
	"log"
	"os"
	"path/filepath"
)

// The system starts a tunnel provider by its bundle's program, which is the CLI
// when its name is tailscale, with the arguments of the manifest's tunnel
// section. "tailscale daemon" is tailscaled.
func init() {
	if len(os.Args) > 1 && filepath.Base(os.Args[0]) == "tailscale" && os.Args[1] == "daemon" {
		os.Args = append([]string{"tailscaled"}, os.Args[2:]...)
	}
	log.SetOutput(levelWriter{})
}

// levelWriter writes to standard error the messages --verbose asks for, which
// among others leaves out one for every connection. What does that elsewhere is
// the code that sends logs to Tailscale, which is not in the build.
type levelWriter struct{}

func (levelWriter) Write(line []byte) (int, error) {
	if messageLevel(line) > args.verbose {
		return len(line), nil
	}
	return os.Stderr.Write(line)
}

// messageLevel returns the level a message is marked with, as logtail reads it:
// "[v1] " or "[v2] " somewhere in it, or "[v\x00JSON]" and a digit.
func messageLevel(line []byte) int {
	if bytes.Contains(line, []byte("[v1] ")) {
		return 1
	}
	if bytes.Contains(line, []byte("[v2] ")) {
		return 2
	}
	if _, after, ok := bytes.Cut(line, []byte("[v\x00JSON]")); ok && len(after) > 0 && after[0] >= '0' && after[0] <= '9' {
		return int(after[0] - '0')
	}
	return 0
}
