#pragma once
#include <functional>
#include <string>
#include <ui/controls.h>

namespace desktop::vnc {

// What the window shows while it is not showing a remote screen: the server to connect to,
// progress, or the password or user name and password the server asks for.
class Form {
public:
  enum class Mode { kServer, kConnecting, kPassword, kCredential };

  // The form's width and margin in logical units; it is centered in the window.
  static constexpr float kWidth = 320;
  static constexpr float kPadding = 8;

  Mode mode = Mode::kServer;
  ui::State<std::string> server{""}, user{""}, password{""};
  // The host being connected to, for the headings, and why the last attempt failed.
  std::string host, status;
  std::function<void()> connect, answer, cancel;
  ui::Lifetime lifetime;

  ui::Element view() const;

  // The height view() needs, in logical units.
  float height() const;

  // Forgets typed credentials.
  void clearSecrets() {
    user.set("");
    password.set("");
  }
};

} // namespace desktop::vnc
