// VNC: connects to a server with libvncclient, waits for the first complete framebuffer update and
// reports the desktop it describes. There is no window yet; see README.md.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <rfb/rfbclient.h>
#include <string>
#include <unistd.h>

namespace desktop::vnc {

// How long the first update may take to arrive, and each wait for part of it.
static constexpr auto kUpdateTimeout = std::chrono::seconds(30);
static constexpr unsigned kWaitMicroseconds = 1000000;

struct Update {
  bool finished = false;
  unsigned rectangles = 0;
  uint64_t pixels = 0;
};

// The client's own data, under a tag of this file's.
static int updateTag;

static Update &update(rfbClient *client) { return *static_cast<Update *>(rfbClientGetClientData(client, &updateTag)); }

static void received(rfbClient *client, int, int, int width, int height) {
  update(client).rectangles++;
  update(client).pixels += uint64_t(width) * uint64_t(height);
}

static void finished(rfbClient *client) { update(client).finished = true; }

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
  // A VeNCrypt X509 credential left empty verifies the server against OpenSSL's default trust store.
  return result;
}

static void usage() {
  std::printf(
      "usage: VNC [libvncclient options] host[:display]\n"
      "       VNC [libvncclient options] host::port\n"
      "\n"
      "Connects, waits for the first complete framebuffer update and reports the desktop.\n"
      "A password or user name is asked for on the terminal when the server wants one.\n");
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

  // 32 bits per pixel, 8 bits each of red, green and blue.
  rfbClient *client = rfbGetClient(8, 3, 4);
  if (!client) {
    std::fprintf(stderr, "VNC: could not allocate the client\n");
    return 1;
  }
  Update progress;
  rfbClientSetClientData(client, &updateTag, &progress);
  client->GotFrameBufferUpdate = received;
  client->FinishedFrameBufferUpdate = finished;
  client->GetPassword = password;
  client->GetCredential = credential;

  // Parses the host and libvncclient's own options, connects and authenticates. It frees the client
  // when it fails.
  if (!rfbInitClient(client, &argc, argv)) {
    std::fprintf(stderr, "VNC: could not connect\n");
    return 1;
  }
  auto connected = std::chrono::steady_clock::now();
  const rfbPixelFormat &format = client->si.format;
  std::printf(
      "VNC: connected to \"%s\" at %s:%d, RFB %d.%d, %dx%d, server format %d bpp depth %d\n",
      client->desktopName ? client->desktopName : "", client->serverHost, client->serverPort, client->major,
      client->minor, client->width, client->height, format.bitsPerPixel, format.depth);

  // rfbInitClient asked for the whole screen.
  int status = 0;
  while (!progress.finished) {
    if (std::chrono::steady_clock::now() - connected > kUpdateTimeout) {
      std::fprintf(stderr, "VNC: no complete update in %lld seconds\n", (long long)kUpdateTimeout.count());
      status = 1;
      break;
    }
    int waited = WaitForMessage(client, kWaitMicroseconds);
    if (waited < 0 || (waited > 0 && !HandleRFBServerMessage(client))) {
      std::fprintf(stderr, "VNC: the connection failed\n");
      status = 1;
      break;
    }
  }
  if (progress.finished) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - connected);
    std::printf("VNC: first update: %u rectangle(s), %llu pixels, in %lld ms\n", progress.rectangles,
                (unsigned long long)progress.pixels, (long long)elapsed.count());
  }
  rfbClientCleanup(client);
  return status;
}

} // namespace desktop::vnc

int main(int argc, char **argv) { return desktop::vnc::run(argc, argv); }
