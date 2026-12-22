// The system's file dialog as cgo sees it, over the Open service.
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Shows an open dialog captioned `title`, in a window of its own, and waits until a person chooses
// a file, which the program may read from then on, or closes the dialog. Writes the file's path to
// `path`, which has room for `size` bytes, ending it with a NUL. Returns zero, or an errno value:
// ECANCELED once the dialog is closed, and ENAMETOOLONG for a path that does not fit. Each call
// shows a dialog of its own, on the thread that makes it.
int desktopFilesChoose(const char *title, char *path, size_t size);

#ifdef __cplusplus
}
#endif
