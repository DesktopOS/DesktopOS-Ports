// VNC: a viewer over libvncclient. It asks for a server in its window, or connects to the one named
// on the command line, asks in the window for a password if the server wants one, then shows the
// remote screen and sends it the window's keyboard and pointer input. See README.md.
#include "viewer.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

namespace desktop::vnc {

static void usage() {
  std::printf("usage: VNC [libvncclient options] [host[:number]]\n"
              "\n"
              "A number below 5900 is a display, port 5900 plus the number; any other is a port.\n"
              "Without a host, the window asks for one. A password or user name the server wants\n"
              "is asked for in the window.\n");
}

static int run(int argc, char **argv) {
  std::vector<std::string> options;
  std::string host;
  for (int index = 1; index < argc; index++) {
    if (!std::strcmp(argv[index], "--help") || !std::strcmp(argv[index], "-h")) {
      usage();
      return 0;
    }
    options.emplace_back(argv[index]);
  }
  // The host is last, as libvncclient reads it; anything before it is libvncclient's options.
  if (!options.empty() && options.back()[0] != '-') {
    host = std::move(options.back());
    options.pop_back();
  }

  base::Executor executor;
  if (!executor.valid()) {
    std::fprintf(stderr, "VNC: could not start\n");
    return 1;
  }
  Viewer viewer(executor, std::move(options), std::move(host));
  const int status = viewer.run();
  if (viewer.detached()) {
    // A thread still connecting is left to the process's end rather than joined, which could take
    // as long as the network does.
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(status);
  }
  return status;
}

} // namespace desktop::vnc

int main(int argc, char **argv) { return desktop::vnc::run(argc, argv); }
