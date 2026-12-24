# The two libraries GLib needs that DesktopOS has no equivalent of.
project('glib-compatibility', 'c', default_options: ['warning_level=3'])

foreach name : ['iconv', 'libintl']
  static_library(name.replace('libintl', 'intl'), name + '.c', install: true)
  install_headers(name + '.h')
endforeach
