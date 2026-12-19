package main

// The GPU: a render node, where the host has one that speaks a native context, and the drivers for it, which are in
// the system image and mounted in each environment that can load them. A command is told where they are with the
// variables each library that loads a driver reads. See services/vms.md#the-gpu in DesktopOS.

import (
	"os"
	"path/filepath"
	"sync"
	"syscall"
	"unsafe"
)

const (
	graphicsNodes = "/dev/dri/[cr]*[0-9]"
	renderNodes   = "/dev/dri/renderD*"

	// Where the drivers are, in the image and in an environment. They were built to be here.
	graphicsDrivers = "/usr/lib/desktop/gpu"
	vulkanManifests = graphicsDrivers + "/share/vulkan/icd.d/"
	eglManifests    = graphicsDrivers + "/share/glvnd/egl_vendor.d/50_mesa."

	// The dynamic loader of the C library the drivers are built against.
	graphicsLoader = "/lib64/ld-linux-x86-64.so.2"
)

// Linux's interface to a virtio GPU: DRM_IOCTL_VIRTGPU_GET_CAPS, and the capability set that says whose native
// context the GPU speaks, as virglrenderer's drm_hw.h defines it.
const (
	getCapabilities    = 0xc0186449
	nativeCapabilities = 6
)

type capabilitiesRequest struct {
	set, version uint32
	address      uint64
	size, _      uint32
}

// The drivers for each kind of GPU, by the kind its capability set names: the name of Vulkan's manifests, libva's name,
// and Mesa's name for OpenGL's where Mesa would not choose it.
var graphicsKinds = map[uint32]struct{ vulkan, video, openGL string }{
	// AMD's, as virtio-gpu numbers it.
	2: {"radeon_icd.", "radeonsi", ""},
	// Intel's xe, DesktopOS's own (DESKTOP_XE_CONTEXT_TYPE), whose OpenGL is drawn through Vulkan.
	0x4458: {"intel_icd.", "iHD", "zink"},
}

// openGraphicsNodes lets every user draw with the GPU, where there is one: a program's buffers are its own. Some
// programs open the display's node to draw, though it has no display.
func openGraphicsNodes() {
	nodes, _ := filepath.Glob(graphicsNodes)
	for _, node := range nodes {
		if err := os.Chmod(node, 0o666); err != nil {
			logf("opening %s to every user: %v", node, err)
		}
	}
}

// graphicsKind returns the kind of the GPU Linux has, or 0 without one.
func graphicsKind() uint32 {
	nodes, _ := filepath.Glob(renderNodes)
	if len(nodes) == 0 {
		return 0
	}
	node, err := os.OpenFile(nodes[0], os.O_RDWR, 0)
	if err != nil {
		logf("opening the GPU: %v", err)
		return 0
	}
	defer node.Close()
	// The wire format, the protocol's version in three parts, then the kind.
	var capabilities [5]uint32
	request := capabilitiesRequest{set: nativeCapabilities, address: uint64(uintptr(unsafe.Pointer(&capabilities))),
		size: uint32(unsafe.Sizeof(capabilities))}
	if _, _, failed := syscall.Syscall(syscall.SYS_IOCTL, node.Fd(), getCapabilities,
		uintptr(unsafe.Pointer(&request))); failed != 0 {
		logf("asking what the GPU is: %v", failed)
		return 0
	}
	return capabilities[4]
}

// graphicsVariables returns what a command in an environment with the drivers mounted is told of them, or nothing
// where the image has no drivers for the GPU.
var graphicsVariables = sync.OnceValue(func() []string {
	kind, known := graphicsKinds[graphicsKind()]
	vulkan := vulkanManifests + kind.vulkan
	if _, err := os.Stat(vulkan + "x86_64.json"); !known || err != nil {
		return nil
	}
	// Each library takes a list, and passes over those of it that a program of the other kind would load.
	variables := []string{
		// Beside the environment's own drivers, one of which may draw on the CPU.
		"VK_ADD_DRIVER_FILES=" + vulkan + "x86_64.json:" + vulkan + "i686.json",
		"__EGL_VENDOR_LIBRARY_FILENAMES=" + eglManifests + "x86_64.json:" + eglManifests + "i686.json",
		"GBM_BACKENDS_PATH=" + graphicsDrivers + "/lib/gbm:" + graphicsDrivers + "/lib32/gbm",
		"LIBVA_DRIVERS_PATH=" + graphicsDrivers + "/lib/dri:" + graphicsDrivers + "/lib32/dri",
		"LIBVA_DRIVER_NAME=" + kind.video,
	}
	if kind.openGL != "" {
		variables = append(variables, "MESA_LOADER_DRIVER_OVERRIDE="+kind.openGL)
	}
	return variables
})

// mountGraphics mounts the drivers in an environment that can load them, and says whether it did. One without GNU's
// C library cannot.
func (e *environment) mountGraphics() bool {
	if graphicsVariables() == nil {
		return false
	}
	root := e.root()
	loader, err := insideRoot(root, graphicsLoader, true)
	if err != nil {
		return false
	}
	if _, err := os.Stat(loader); err != nil {
		return false
	}
	target, err := insideRoot(root, graphicsDrivers, true)
	if err == nil {
		err = os.MkdirAll(target, 0o755)
	}
	if err == nil {
		err = syscall.Mount(graphicsDrivers, target, "", syscall.MS_BIND, "")
	}
	if err != nil {
		logf("mounting the GPU's drivers in %s: %v", e.reference, err)
		return false
	}
	return true
}
