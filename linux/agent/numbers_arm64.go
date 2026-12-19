package main

// System calls the syscall package does not name on arm64, or names differently on each architecture.
const (
	systemCallBPF       = 280
	systemCallSetns     = 268
	systemCallFstatat   = 79
	systemCallRenameat2 = 276
	systemCallOpenat2   = 437
)
