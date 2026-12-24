# GLib

This port builds the core library of [GLib](https://gitlab.gnome.org/GNOME/glib) 2.90, libglib-2.0, for
the ports that link it. It is a library and makes no bundle: a port's recipe asks for it with
`port.other("glib")`, passes its `prefix` where it configures, and adds `glib.recipe.licenses(glib)`
to the files it stages.

```python
glib = port.other("glib")
port.library(source, "slirp", uses=[glib.prefix])
```

`./ports.py build glib` builds it alone.

## How it is ported

[port.py](port.py) builds three static libraries into the port's prefix, each with Meson:

- PCRE2, from its release archive, which GLib's regular expressions use.
- The two libraries GLib needs and the C library does not have, in [src](src): `iconv`, which
  converts only from UTF-8 to itself, and `libintl`, which gives every message back as it is.
- GLib.

The [patches](patches):

- `glib_only` is a build option that leaves out GObject, GIO, GModule and GThread, and with them
  libffi and D-Bus.
- `g_unix_fd_query_path` fails with `G_FILE_ERROR_NOSYS`: no call gives the path a descriptor was
  opened by.

## What does not work

- Converting to or from an encoding other than UTF-8.
- Translated messages.
