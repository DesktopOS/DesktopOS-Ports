// The program's item on DesktopOS's bar as cgo sees it, published through the bar library.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What an entry is, as bar::Entry::Kind: one the program is told of when it is chosen, a rule, one
// opening another of the item's menus in its place, and ones whose value the Shell copies or opens.
enum {
  kDesktopBarAction,
  kDesktopBarSeparator,
  kDesktopBarMenu,
  kDesktopBarCopy,
  kDesktopBarLink,
};

// An entry's mark, as bar::Mark.
enum { kDesktopBarNoMark, kDesktopBarCheck, kDesktopBarRadio };

typedef struct {
  int kind;
  const char *identifier;
  const char *label;
  const char *detail;
  // The menu a kDesktopBarMenu entry opens, or what a kDesktopBarCopy entry copies or a
  // kDesktopBarLink entry opens.
  const char *value;
  bool enabled;
  int mark;
} DesktopBarEntry;

typedef struct {
  const char *identifier;
  const DesktopBarEntry *entries;
  size_t count;
  // The room a menu that grows while open asks for, or zero.
  uint16_t width;
  uint16_t rows;
} DesktopBarMenu;

typedef struct {
  const char *name;
  const char *tooltip;
  // A picture of the bundle's own icon set.
  const char *icon;
  const DesktopBarMenu *menus;
  size_t count;
} DesktopBarState;

// Puts the program's item on the bar, served from a thread of its own, and puts it there again
// whenever the desktop lets go of it, as when the Shell restarts. It shows nothing until
// desktopBarPublish. Returns zero, or an errno value: EACCES for a program not given windows:bar.
// Call once.
int desktopBarStart(void);

// What the item shows from now on, copied before this returns.
void desktopBarPublish(const DesktopBarState *state);

// Waits until an action entry is chosen, and writes its identifier to `entry`, which has room for
// `size` bytes, ending it with a NUL. Returns its length, or -1 for one that does not fit.
long desktopBarNext(char *entry, size_t size);

#ifdef __cplusplus
}
#endif
