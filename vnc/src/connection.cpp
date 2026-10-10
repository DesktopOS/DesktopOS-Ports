#include "connection.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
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

Connection::Connection(rfbClient *client)
    : client_(client), name_(client->desktopName ? client->desktopName : "") {
  rfbClientSetClientData(client_, &tag, this);
  client_->GotFrameBufferUpdate = received;
  client_->FinishedFrameBufferUpdate = finished;
  screen_.width = client_->width;
  screen_.height = client_->height;
  screen_.pixels.assign(size_t(screen_.width) * screen_.height, 0);
}

Connection::~Connection() {
  stop();
  for (int &end : wake_) {
    if (end >= 0) {
      close(end);
      end = -1;
    }
  }
  rfbClientCleanup(client_);
}

Connection &Connection::of(rfbClient *client) {
  return *static_cast<Connection *>(rfbClientGetClientData(client, &tag));
}

bool Connection::start() {
  if (pipe(wake_)) {
    std::fprintf(stderr, "VNC: could not make a pipe: %s\n", strerror(errno));
    return false;
  }
  try {
    auto [threadEnd, windowEnd] = base::Event::create();
    threadEnd_ = std::move(threadEnd);
    windowEnd_ = std::move(windowEnd);
    thread_ = std::thread([this] { run(); });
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
  stopping_ = true;
  // Ends a read the thread is blocked in; the pipe ends a poll.
  shutdown(client_->sock, SHUT_RDWR);
  wake();
  thread_.join();
}

void Connection::wake() {
  // At most one byte is ever waiting, so the pipe cannot fill and block the window.
  if (!wakePending_.exchange(true)) {
    const char byte = 0;
    (void)!write(wake_[1], &byte, 1);
  }
}

void Connection::send(const Message *messages, size_t count) {
  if (!count) {
    return;
  }
  {
    std::lock_guard lock(queueMutex_);
    for (size_t i = 0; i < count; i++) {
      const auto &message = messages[i];
      if (!message.key && !queue_.empty() && !queue_.back().key &&
          queue_.back().buttons == message.buttons) {
        queue_.back() = message;
      } else {
        queue_.push_back(message);
      }
    }
  }
  wake();
}

bool Connection::sendQueued() {
  std::vector<Message> messages;
  {
    std::lock_guard lock(queueMutex_);
    messages.swap(queue_);
  }
  for (const auto &message : messages) {
    const bool sent = message.key
                          ? SendKeyEvent(client_, message.keysym, message.down)
                          : SendPointerEvent(client_, message.x, message.y, message.buttons);
    if (!sent) {
      return false;
    }
  }
  return true;
}

void Connection::run() {
  while (!stopping_) {
    if (!sendQueued()) {
      break;
    }
    // libvncclient reads ahead into its own buffer, and OpenSSL can hold decrypted bytes, neither
    // of which the socket reports; poll only when both are empty.
    const bool buffered =
        client_->buffered > 0 ||
        (client_->tlsSession && SSL_pending(static_cast<SSL *>(client_->tlsSession)) > 0);
    if (!buffered) {
      pollfd descriptors[2] = {{client_->sock, POLLIN, 0}, {wake_[0], POLLIN, 0}};
      if (poll(descriptors, 2, -1) < 0) {
        if (errno == EINTR) {
          continue;
        }
        std::fprintf(stderr, "VNC: waiting for the server failed: %s\n", strerror(errno));
        break;
      }
      if (descriptors[1].revents) {
        wakePending_ = false;
        char bytes[16];
        (void)!read(wake_[0], bytes, sizeof bytes);
      }
      if (!descriptors[0].revents) {
        continue;
      }
    }
    if (stopping_ || !HandleRFBServerMessage(client_)) {
      break;
    }
  }
  end(!stopping_);
}

void Connection::end(bool failed) {
  {
    std::lock_guard lock(screen_.mutex);
    screen_.ended = true;
    screen_.failed = failed;
  }
  threadEnd_.signalPeer(0, kScreenChanged);
}

void Connection::received(rfbClient *client, int x, int y, int width, int height) {
  // Clamped, since the rectangle is the server's word.
  const int x0 = std::clamp(x, 0, client->width), y0 = std::clamp(y, 0, client->height);
  const int x1 = std::clamp(x + width, x0, client->width),
            y1 = std::clamp(y + height, y0, client->height);
  if (x1 > x0 && y1 > y0) {
    of(client).updated_.push_back(
        {uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)});
  }
}

void Connection::finished(rfbClient *client) { of(client).publish(); }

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

void Connection::publish() {
  const auto *source = reinterpret_cast<const uint32_t *>(client_->frameBuffer);
  const auto width = uint32_t(client_->width), height = uint32_t(client_->height);
  {
    std::lock_guard lock(screen_.mutex);
    if (screen_.width != width || screen_.height != height) {
      screen_.width = width;
      screen_.height = height;
      screen_.pixels.assign(size_t(width) * height, 0);
      screen_.resized = true;
      screen_.damage.clear();
      updated_.assign(1, {0, 0, width, height});
    }
    if (source) {
      for (const auto &r : updated_) {
        for (uint32_t y = r.y; y < r.y + r.height; y++) {
          const size_t row = size_t(y) * width;
          std::memcpy(&screen_.pixels[row + r.x], source + row + r.x, size_t(r.width) * 4);
        }
      }
    }
    screen_.damage.insert(screen_.damage.end(), updated_.begin(), updated_.end());
    if (screen_.damage.size() > kMaximumDamage) {
      screen_.damage.assign(1, bounds(screen_.damage));
    }
  }
  updated_.clear();
  threadEnd_.signalPeer(0, kScreenChanged);
}

} // namespace desktop::vnc
