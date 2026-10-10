// VNC: a viewer over libvncclient. It connects and authenticates on the terminal it was started
// from, then shows the remote screen in a window and sends it the window's keyboard and pointer
// input. See README.md.
#include "connection.h"
#include "viewer.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <rfb/rfbclient.h>
#include <unistd.h>

namespace desktop::vnc {

// libvncclient's own log puts a timestamp before each line with no space after it; these leave it
// out, and keep errors on standard error.
static void report(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stdout, format, arguments);
  va_end(arguments);
  std::fflush(stdout);
}

static void reportError(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stderr, format, arguments);
  va_end(arguments);
}

// libvncclient frees what these return.
static char *password(rfbClient *) {
  const char *typed = getpass("Password: ");
  return strdup(typed ? typed : "");
}

static rfbCredential *credential(rfbClient *, int type) {
  auto *result = static_cast<rfbCredential *>(calloc(1, sizeof(rfbCredential)));
  if (!result) {
    return nullptr;
  }
  if (type == rfbCredentialTypeUser) {
    std::printf("User name: ");
    std::fflush(stdout);
    char name[256] = {};
    if (!std::fgets(name, sizeof name, stdin)) {
      free(result);
      return nullptr;
    }
    name[std::strcspn(name, "\r\n")] = 0;
    const char *typed = getpass("Password: ");
    result->userCredential.username = strdup(name);
    result->userCredential.password = strdup(typed ? typed : "");
  }
  // A VeNCrypt X509 credential left empty verifies the server against OpenSSL's default trust
  // store.
  return result;
}

static void usage() {
  std::printf(
      "usage: VNC [libvncclient options] host[:number]\n"
      "\n"
      "A number below 5900 is a display, port 5900 plus the number; any other is a port.\n"
      "Connects, asking on this terminal for a password or user name if the server wants one,\n"
      "then shows the remote screen in a window until the window is closed.\n");
}

static int run(int argc, char **argv) {
  for (int index = 1; index < argc; index++) {
    if (!std::strcmp(argv[index], "--help") || !std::strcmp(argv[index], "-h")) {
      usage();
      return 0;
    }
  }
  if (argc < 2) {
    usage();
    return 2;
  }
  rfbClientLog = report;
  rfbClientErr = reportError;

  // 32 bits per pixel with 8 per channel, laid out as window surfaces are (BGRA in memory), so a
  // screen at the window's size is copied rather than converted.
  rfbClient *client = rfbGetClient(8, 3, 4);
  if (!client) {
    std::fprintf(stderr, "VNC: could not allocate the client\n");
    return 1;
  }
  client->format.redShift = 16;
  client->format.greenShift = 8;
  client->format.blueShift = 0;
  client->GetPassword = password;
  client->GetCredential = credential;

  // Parses the host and libvncclient's own options, connects and authenticates. It frees the client
  // when it fails.
  if (!rfbInitClient(client, &argc, argv)) {
    std::fprintf(stderr, "VNC: could not connect\n");
    return 1;
  }
  std::printf("VNC: connected to \"%s\", %dx%d\n", client->desktopName ? client->desktopName : "",
              client->width, client->height);

  Connection connection(client);
  base::Executor executor;
  if (!executor.valid() || !connection.start()) {
    std::fprintf(stderr, "VNC: could not start\n");
    return 1;
  }
  Viewer viewer(executor, connection);
  const int status = viewer.run();
  connection.stop();
  return status;
}

} // namespace desktop::vnc

int main(int argc, char **argv) { return desktop::vnc::run(argc, argv); }
