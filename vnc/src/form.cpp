#include "form.h"

namespace desktop::vnc {

// The sizes of the visual style: labels 18 units tall, fields and buttons 22, four apart.
static constexpr float kLabel = 18, kControl = 22, kGap = 4;

ui::Element Form::view() const {
  std::vector<ui::Element> children;
  auto act = [this](const std::function<void()> &callback) {
    return ui::Action{lifetime.token(), [&callback] {
                        if (callback) {
                          callback();
                        }
                      }};
  };
  switch (mode) {
  case Mode::kServer: {
    children.push_back(ui::label("heading", "Connect to a VNC server", ui::LabelStyle::Heading));
    auto field = ui::field("server", "Host, host:display or host:port", server.bind(), true);
    field.maxLength = 255;
    children.push_back(std::move(field));
    break;
  }
  case Mode::kConnecting:
    children.push_back(
        ui::label("heading", "Connecting to " + host + "…", ui::LabelStyle::Heading));
    break;
  case Mode::kPassword:
  case Mode::kCredential: {
    children.push_back(ui::label("heading", host + " asks for a password", ui::LabelStyle::Heading));
    if (mode == Mode::kCredential) {
      auto name = ui::field("user", "User name", user.bind(), true);
      name.maxLength = 255;
      children.push_back(std::move(name));
    }
    auto secret = ui::field("password", "Password", password.bind(), true);
    secret.secret = true;
    secret.maxLength = 255;
    children.push_back(std::move(secret));
    break;
  }
  }
  if (!status.empty()) {
    children.push_back(ui::label("status", status, ui::LabelStyle::Secondary));
  }
  switch (mode) {
  case Mode::kServer:
    children.push_back(ui::row(
        "buttons", {ui::spacer("before"), ui::defaultButton("connect", "Connect", act(connect),
                                                            !server.get().empty())}));
    break;
  case Mode::kConnecting:
    break;
  case Mode::kPassword:
  case Mode::kCredential:
    children.push_back(ui::row("buttons", {ui::spacer("before"),
                                           ui::defaultButton("answer", "Connect", act(answer)),
                                           ui::button("cancel", "Cancel", act(cancel))}));
    break;
  }
  return ui::column("form", std::move(children));
}

float Form::height() const {
  float height = 2 * kPadding + kLabel;
  if (mode == Mode::kServer || mode == Mode::kPassword) {
    height += kGap + kControl;
  } else if (mode == Mode::kCredential) {
    height += 2 * (kGap + kControl);
  }
  if (!status.empty()) {
    height += kGap + kLabel;
  }
  if (mode != Mode::kConnecting) {
    height += kGap + kControl;
  }
  return height;
}

} // namespace desktop::vnc
