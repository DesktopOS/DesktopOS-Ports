#include "connection.h"
#include "text.h"
#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace desktop::vnc {

// Rectangles beyond this many in one hand-over are merged into their bounding box: drawing a few
// spare pixels costs less than clipping to hundreds of small areas.
static constexpr size_t kMaximumDamage = 64;

static int tag;

// libvncclient's last error line, which says why a connection failed. Its log calls carry no
// client, but there is one connection at a time.
static std::mutex errorMutex;
static std::string lastError;

// Whether libvncclient's log reaches standard output and error.
static std::atomic<bool> logging{true};

// libvncclient's own log puts a timestamp before each line with no space after it; these leave it
// out, keep errors on standard error, and remember the last error for the window.
static void report(const char *format, ...) {
  if (!logging) {
    return;
  }
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stdout, format, arguments);
  va_end(arguments);
  std::fflush(stdout);
}

static void reportError(const char *format, ...) {
  char line[256];
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(line, sizeof line, format, arguments);
  va_end(arguments);
  if (logging) {
    std::fputs(line, stderr);
  }
  std::string text(line);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
    text.pop_back();
  }
  if (!text.empty()) {
    std::lock_guard lock(errorMutex);
    lastError = std::move(text);
  }
}

static std::string takeError() {
  std::lock_guard lock(errorMutex);
  return std::exchange(lastError, {});
}

static Shared &of(rfbClient *client) {
  return *static_cast<Shared *>(rfbClientGetClientData(client, &tag));
}

Shared::~Shared() {
  for (int &end : wake) {
    if (end >= 0) {
      close(end);
      end = -1;
    }
  }
}

static void end(Shared &shared, bool failed, std::string error) {
  {
    std::lock_guard lock(shared.mutex);
    shared.phase = Phase::kEnded;
    shared.failed = failed;
    shared.error = std::move(error);
  }
  shared.signal();
}

// Waits for the window to answer a prompt. False if it was cancelled or the connection is stopping.
static bool ask(Shared &shared, Prompt::Kind kind, std::string &user, std::string &password) {
  std::unique_lock lock(shared.mutex);
  shared.prompt = {};
  shared.prompt.kind = kind;
  shared.signal();
  shared.prompted.wait(lock, [&] { return shared.prompt.answered || shared.stopping; });
  const bool given = shared.prompt.answered && shared.prompt.given && !shared.stopping;
  user = std::move(shared.prompt.user);
  password = std::move(shared.prompt.password);
  shared.prompt = {};
  return given;
}

// libvncclient frees what these return. A cancelled password is empty, which the server refuses.
static char *password(rfbClient *client) {
  std::string user, typed;
  ask(of(client), Prompt::Kind::kPassword, user, typed);
  return strdup(typed.c_str());
}

static rfbCredential *credential(rfbClient *client, int type) {
  auto *result = static_cast<rfbCredential *>(calloc(1, sizeof(rfbCredential)));
  if (!result) {
    return nullptr;
  }
  if (type == rfbCredentialTypeUser) {
    std::string user, typed;
    if (!ask(of(client), Prompt::Kind::kCredential, user, typed)) {
      free(result);
      return nullptr;
    }
    result->userCredential.username = strdup(user.c_str());
    result->userCredential.password = strdup(typed.c_str());
  }
  // A VeNCrypt X509 credential left empty verifies the server against OpenSSL's default trust
  // store.
  return result;
}

static void received(rfbClient *client, int x, int y, int width, int height) {
  // Clamped, since the rectangle is the server's word.
  const int x0 = std::clamp(x, 0, client->width), y0 = std::clamp(y, 0, client->height);
  const int x1 = std::clamp(x + width, x0, client->width),
            y1 = std::clamp(y + height, y0, client->height);
  if (x1 > x0 && y1 > y0) {
    of(client).updated.push_back(
        {uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)});
  }
}

static window::Rectangle bounds(const std::vector<window::Rectangle> &rectangles) {
  uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0, y1 = 0;
  for (const auto &r : rectangles) {
    x0 = std::min(x0, r.x);
    y0 = std::min(y0, r.y);
    x1 = std::max(x1, r.x + r.width);
    y1 = std::max(y1, r.y + r.height);
  }
  return {x0, y0, x1 - x0, y1 - y0};
}

// Copies what this update changed into the window's screen, at the end of each update.
static void finished(rfbClient *client) {
  auto &shared = of(client);
  const auto *source = reinterpret_cast<const uint32_t *>(client->frameBuffer);
  const auto width = uint32_t(client->width), height = uint32_t(client->height);
  {
    std::lock_guard lock(shared.mutex);
    auto &screen = shared.screen;
    if (screen.width != width || screen.height != height) {
      screen.width = width;
      screen.height = height;
      screen.pixels.assign(size_t(width) * height, 0);
      screen.resized = true;
      screen.damage.clear();
      shared.updated.assign(1, {0, 0, width, height});
    }
    if (source) {
      for (const auto &r : shared.updated) {
        for (uint32_t y = r.y; y < r.y + r.height; y++) {
          const size_t row = size_t(y) * width;
          std::memcpy(&screen.pixels[row + r.x], source + row + r.x, size_t(r.width) * 4);
        }
      }
    }
    screen.damage.insert(screen.damage.end(), shared.updated.begin(), shared.updated.end());
    if (screen.damage.size() > kMaximumDamage) {
      screen.damage.assign(1, bounds(screen.damage));
    }
    // libvncclient keeps the screen ExtendedDesktopSize described, which SetDesktopSize needs.
    shared.resizable = client->screen.width != 0;
  }
  shared.updated.clear();
  shared.signal();
}

static void cutText(rfbClient *client, const char *text, int length) {
  auto &shared = of(client);
  {
    std::lock_guard lock(shared.mutex);
    shared.clipboard = std::string(text, size_t(std::max(length, 0)));
  }
  shared.signal();
}

// A cursor shape, which libvncclient has decoded into rcSource in the client's pixel format and
// rcMask, a byte per pixel saying whether it is part of the cursor.
static void cursorShape(rfbClient *client, int hotspotX, int hotspotY, int width, int height,
                        int bytesPerPixel) {
  auto &shared = of(client);
  Cursor cursor;
  if (width > 0 && height > 0 && bytesPerPixel == 4 && client->rcSource && client->rcMask) {
    cursor.width = uint32_t(width);
    cursor.height = uint32_t(height);
    cursor.hotspotX = uint32_t(std::clamp(hotspotX, 0, width - 1));
    cursor.hotspotY = uint32_t(std::clamp(hotspotY, 0, height - 1));
    const auto *source = reinterpret_cast<const uint32_t *>(client->rcSource);
    cursor.pixels.resize(size_t(width) * height);
    for (size_t i = 0; i < cursor.pixels.size(); i++) {
      cursor.pixels[i] = client->rcMask[i] ? 0xff000000 | (source[i] & 0xffffff) : 0;
    }
  }
  {
    std::lock_guard lock(shared.mutex);
    shared.cursor = std::move(cursor);
  }
  shared.signal();
}

static bool sendQueued(Shared &shared) {
  std::vector<Message> messages;
  {
    std::lock_guard lock(shared.mutex);
    messages.swap(shared.queue);
  }
  auto *client = shared.client;
  for (auto &message : messages) {
    bool sent = true;
    switch (message.kind) {
    case Message::Kind::kKey:
      sent = SendKeyEvent(client, message.keysym, message.down);
      break;
    case Message::Kind::kPointer:
      sent = SendPointerEvent(client, message.x, message.y, message.buttons);
      break;
    case Message::Kind::kText: {
      auto text = latin1FromUtf8(message.text);
      sent = SendClientCutText(client, text.data(), int(text.size()));
      break;
    }
    case Message::Kind::kResize:
      // Without a screen from ExtendedDesktopSize the server cannot be asked; libvncclient would
      // also stop asking for updates until a reply that never comes.
      if (client->screen.width) {
        sent = SendExtDesktopSize(client, message.x, message.y);
      }
      break;
    }
    if (!sent) {
      return false;
    }
  }
  return true;
}

static void run(std::shared_ptr<Shared> owned) {
  auto &shared = *owned;
  takeError();
  rfbClient *client = rfbGetClient(8, 3, 4);
  if (!client) {
    end(shared, true, "Could not allocate the client.");
    return;
  }
  // 32 bits per pixel with 8 per channel, laid out as window surfaces are (BGRA in memory), so a
  // screen at the window's size is copied rather than converted.
  client->format.redShift = 16;
  client->format.greenShift = 8;
  client->format.blueShift = 0;
  client->appData.useRemoteCursor = TRUE;
  client->GetPassword = password;
  client->GetCredential = credential;
  client->GotFrameBufferUpdate = received;
  client->FinishedFrameBufferUpdate = finished;
  client->GotXCutText = cutText;
  client->GotCursorShape = cursorShape;
  rfbClientSetClientData(client, &tag, &shared);

  std::vector<char *> argv;
  static char program[] = "VNC";
  argv.push_back(program);
  for (auto &argument : shared.arguments) {
    argv.push_back(argument.data());
  }
  int argc = int(argv.size());
  argv.push_back(nullptr);

  // Parses the host and libvncclient's own options, connects and authenticates, asking the window
  // for what the server wants. It frees the client when it fails.
  if (!rfbInitClient(client, &argc, argv.data())) {
    auto error = takeError();
    end(shared, !shared.stopping, error.empty() ? "Could not connect." : error);
    return;
  }
  report("VNC: connected to \"%s\", %dx%d\n", client->desktopName ? client->desktopName : "",
         client->width, client->height);
  {
    std::lock_guard lock(shared.mutex);
    shared.client = client;
    shared.name = client->desktopName ? client->desktopName : "";
    shared.screen.width = uint32_t(client->width);
    shared.screen.height = uint32_t(client->height);
    shared.screen.pixels.assign(size_t(client->width) * client->height, 0);
    shared.phase = Phase::kConnected;
  }
  shared.socket = client->sock;
  shared.signal();

  while (!shared.stopping) {
    if (!sendQueued(shared)) {
      break;
    }
    // libvncclient reads ahead into its own buffer, and OpenSSL can hold decrypted bytes, neither
    // of which the socket reports; poll only when both are empty.
    const bool buffered =
        client->buffered > 0 ||
        (client->tlsSession && SSL_pending(static_cast<SSL *>(client->tlsSession)) > 0);
    if (!buffered) {
      pollfd descriptors[2] = {{client->sock, POLLIN, 0}, {shared.wake[0], POLLIN, 0}};
      if (poll(descriptors, 2, -1) < 0) {
        if (errno == EINTR) {
          continue;
        }
        reportError("VNC: waiting for the server failed: %s\n", strerror(errno));
        break;
      }
      if (descriptors[1].revents) {
        shared.wakePending = false;
        char bytes[16];
        (void)!read(shared.wake[0], bytes, sizeof bytes);
      }
      if (!descriptors[0].revents) {
        continue;
      }
    }
    if (shared.stopping || !HandleRFBServerMessage(client)) {
      break;
    }
  }
  {
    std::lock_guard lock(shared.mutex);
    shared.client = nullptr;
  }
  shared.socket = -1;
  rfbClientCleanup(client);
  auto error = takeError();
  end(shared, !shared.stopping, error.empty() ? "The connection ended." : error);
}

static void wake(Shared &shared) {
  // At most one byte is ever waiting, so the pipe cannot fill and block the window.
  if (!shared.wakePending.exchange(true)) {
    const char byte = 0;
    (void)!write(shared.wake[1], &byte, 1);
  }
}

void Connection::log(bool enabled) { logging = enabled; }

Connection::Connection(std::vector<std::string> arguments) : shared_(std::make_shared<Shared>()) {
  rfbClientLog = report;
  rfbClientErr = reportError;
  shared_->arguments = std::move(arguments);
}

Connection::~Connection() { stop(); }

bool Connection::start() {
  if (pipe(shared_->wake)) {
    std::fprintf(stderr, "VNC: could not make a pipe: %s\n", strerror(errno));
    return false;
  }
  try {
    auto [threadEnd, windowEnd] = base::Event::create();
    shared_->threadEnd = std::move(threadEnd);
    shared_->windowEnd = std::move(windowEnd);
    thread_ = std::thread(run, shared_);
  } catch (const std::exception &error) {
    std::fprintf(stderr, "VNC: could not start the connection: %s\n", error.what());
    return false;
  }
  return true;
}

void Connection::stop() {
  if (!thread_.joinable()) {
    return;
  }
  bool connecting;
  {
    std::lock_guard lock(shared_->mutex);
    shared_->stopping = true;
    connecting = shared_->phase == Phase::kConnecting;
  }
  shared_->prompted.notify_all();
  // Ends a read the thread is blocked in; the pipe ends a poll.
  if (const int socket = shared_->socket; socket >= 0) {
    shutdown(socket, SHUT_RDWR);
  }
  wake(*shared_);
  if (connecting) {
    thread_.detach();
    detached_ = true;
  } else {
    thread_.join();
  }
}

void Connection::send(std::vector<Message> messages) {
  if (messages.empty()) {
    return;
  }
  {
    std::lock_guard lock(shared_->mutex);
    auto &queue = shared_->queue;
    for (auto &message : messages) {
      const bool motion = message.kind == Message::Kind::kPointer;
      if (motion && !queue.empty() && queue.back().kind == Message::Kind::kPointer &&
          queue.back().buttons == message.buttons) {
        queue.back() = std::move(message);
      } else {
        queue.push_back(std::move(message));
      }
    }
  }
  wake(*shared_);
}

void Connection::answer(bool given, std::string user, std::string password) {
  {
    std::lock_guard lock(shared_->mutex);
    if (shared_->prompt.kind == Prompt::Kind::kNone) {
      return;
    }
    shared_->prompt.answered = true;
    shared_->prompt.given = given;
    shared_->prompt.user = std::move(user);
    shared_->prompt.password = std::move(password);
  }
  shared_->prompted.notify_all();
}

} // namespace desktop::vnc
