package main

import (
	"os"
	"syscall"
	"unsafe"
)

// The syscall package has no AF_VSOCK addresses, and its Accept closes a connection whose address it cannot
// decode, so sockets are made with the system calls themselves.

const (
	afVsock  = 40
	hostCid  = 2
	anyCid   = 0xffffffff
	sockSize = 16
)

// struct sockaddr_vm.
type vsockAddress struct {
	family    uint16
	reserved1 uint16
	port      uint32
	cid       uint32
	flags     uint8
	zero      [3]uint8
}

func vsockSocket() (int, error) {
	return syscall.Socket(afVsock, syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC, 0)
}

func vsockCall(number uintptr, fd int, cid, port uint32) error {
	address := vsockAddress{family: afVsock, port: port, cid: cid}
	_, _, errno := syscall.Syscall(number, uintptr(fd), uintptr(unsafe.Pointer(&address)), sockSize)
	if errno != 0 {
		return errno
	}
	return nil
}

// vsockListen listens on `port` of this guest.
func vsockListen(port uint32) (int, error) {
	fd, err := vsockSocket()
	if err != nil {
		return -1, err
	}
	if err = vsockCall(syscall.SYS_BIND, fd, anyCid, port); err == nil {
		err = syscall.Listen(fd, 16)
	}
	if err != nil {
		syscall.Close(fd)
		return -1, err
	}
	return fd, nil
}

// vsockAccept waits for a connection to a listening socket. One `polled` is a file the runtime waits on without
// holding a thread.
func vsockAccept(listener int, polled bool) (*os.File, error) {
	flags := uintptr(syscall.SOCK_CLOEXEC)
	if polled {
		flags |= syscall.SOCK_NONBLOCK
	}
	for {
		fd, _, errno := syscall.Syscall6(syscall.SYS_ACCEPT4, uintptr(listener), 0, 0, flags, 0, 0)
		if errno == syscall.EINTR {
			continue
		}
		if errno != 0 {
			return nil, errno
		}
		return os.NewFile(fd, "vsock"), nil
	}
}

// vsockConnect connects to `port` of the host.
func vsockConnect(port uint32) (*os.File, error) {
	fd, err := vsockSocket()
	if err != nil {
		return nil, err
	}
	for {
		err = vsockCall(syscall.SYS_CONNECT, fd, hostCid, port)
		if err != syscall.EINTR {
			break
		}
	}
	if err != nil {
		syscall.Close(fd)
		return nil, err
	}
	return os.NewFile(uintptr(fd), "vsock"), nil
}

// vsockDial connects to `port` of the host, and returns the connection as a file the runtime waits on without
// holding a thread.
func vsockDial(port uint32) (*os.File, error) {
	fd, err := vsockSocket()
	if err != nil {
		return nil, err
	}
	for {
		err = vsockCall(syscall.SYS_CONNECT, fd, hostCid, port)
		if err != syscall.EINTR {
			break
		}
	}
	if err == nil {
		err = syscall.SetNonblock(fd, true)
	}
	if err != nil {
		syscall.Close(fd)
		return nil, err
	}
	return os.NewFile(uintptr(fd), "vsock"), nil
}
