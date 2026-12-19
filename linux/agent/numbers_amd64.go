package main

// System calls the syscall package does not name on x86_64, or names differently on each architecture.
const (
	systemCallBPF       = 321
	systemCallSetns     = 308
	systemCallFstatat   = 262
	systemCallRenameat2 = 316
	systemCallOpenat2   = 437
)
