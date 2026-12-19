package main

// An environment's root. What runs in an environment is in a mount namespace of the environment's, whose root is the
// environment's own, and not in a chroot: Linux refuses a chrooted program a user namespace, which is what the
// sandboxes of Chromium, Electron's programs and Bubblewrap are made of. The namespace has the mounts the agent made
// in the environment before it, and none of the agent's others.

import (
	"fmt"
	"os"
	"runtime"
	"syscall"
)

func init() {
	// Keeps the first thread for main, whose namespaces /proc/self shows as the agent's.
	runtime.LockOSThread()
}

// onThread runs `do` on a thread that ends with it, for what changes the thread's root or namespaces.
func onThread(do func() error) error {
	done := make(chan error)
	go func() {
		// A goroutine that ends without unlocking its thread ends the thread.
		runtime.LockOSThread()
		done <- do()
	}()
	return <-done
}

// separate makes the environment's namespace, once all that is mounted in the environment is.
func (e *environment) separate() error {
	root := e.root()
	return onThread(func() error {
		if err := syscall.Unshare(syscall.CLONE_NEWNS); err != nil {
			return fmt.Errorf("making a mount namespace: %w", err)
		}
		if err := syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, ""); err != nil {
			return fmt.Errorf("separating its mounts: %w", err)
		}
		// Only a mount can be a root.
		if err := syscall.Mount(root, root, "", syscall.MS_BIND|syscall.MS_REC, ""); err != nil {
			return fmt.Errorf("mounting %s: %w", root, err)
		}
		namespace, err := syscall.Open(fmt.Sprintf("/proc/%d/task/%d/ns/mnt", os.Getpid(), syscall.Gettid()),
			syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
		if err != nil {
			return fmt.Errorf("opening the namespace: %w", err)
		}
		if err = syscall.Chdir(root); err == nil {
			// Puts the old root over the new one, from where it is unmounted.
			if err = syscall.PivotRoot(".", "."); err == nil {
				err = syscall.Unmount(".", syscall.MNT_DETACH)
			}
		}
		if err != nil {
			syscall.Close(namespace)
			return fmt.Errorf("changing the root: %w", err)
		}
		e.namespace = namespace
		return nil
	})
}

// unseparate lets go of the namespace, which then lasts as long as what runs in it.
func (e *environment) unseparate() {
	if e.namespace > 0 {
		syscall.Close(e.namespace)
	}
	e.namespace = 0
}

// start starts a program in an environment, or in the image's own userland without one. The program and its directory
// are paths there.
func (e *environment) start(program string, arguments []string, attributes *syscall.ProcAttr) (int,
	chan syscall.WaitStatus, error) {
	return children.start(func() (pid int, err error) {
		if e == nil {
			return syscall.ForkExec(program, arguments, attributes)
		}
		err = onThread(func() error {
			// A process starts with the root and namespaces of the thread that starts it. Only a thread that
			// shares its root with no other can enter a mount namespace.
			if err := syscall.Unshare(syscall.CLONE_FS); err != nil {
				return err
			}
			if _, _, failed := syscall.RawSyscall(systemCallSetns, uintptr(e.namespace), syscall.CLONE_NEWNS,
				0); failed != 0 {
				return failed
			}
			pid, err = syscall.ForkExec(program, arguments, attributes)
			return err
		})
		return pid, err
	})
}
