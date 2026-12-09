#include "desktopkeys.h"
#include <algorithm>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <errno.h>
#include <exception>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <new>

using namespace desktop;

namespace {
// The answer of `call`, a function of a connection to the agent. No exception may reach Go.
template <typename Call> int withAgent(Call &&call) {
  try {
    auto opened = base::openService("keys");
    if (!opened.ok()) {
      return static_cast<int>(opened.status());
    }
    base::rpc::Client transport(opened.handles.service.take(), rpc::Keys::kInterfaceId);
    rpc::Keys::Client keys(transport);
    return call(keys);
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  } catch (const std::exception &) {
    return EIO;
  }
}

capnp::Data::Reader keyOf(const uint8_t *key) { return {key, kDesktopKeySize}; }

// Copies an answer of exactly `size` bytes.
int take(capnp::Data::Reader from, uint8_t *to, size_t size) {
  if (from.size() != size) {
    return EIO;
  }
  std::copy(from.begin(), from.end(), to);
  return 0;
}
} // namespace

int desktopKeysSecret(const char *name, uint8_t *secret) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto request = keys.secretRequest();
    request.setName(name);
    auto answered = request.send().wait();
    return answered.ok() ? take(answered.results().getSecret(), secret, kDesktopKeySize)
                         : static_cast<int>(answered.status());
  });
}

int desktopKeysMake(bool agrees, const char *label, uint8_t *key) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto request = keys.makeApplicationKeyRequest();
    request.setType(agrees ? ::ApplicationKeyType::X25519 : ::ApplicationKeyType::ED25519);
    request.setLabel(label);
    auto answered = request.send().wait();
    return answered.ok() ? take(answered.results().getKey(), key, kDesktopKeySize)
                         : static_cast<int>(answered.status());
  });
}

int desktopKeysSign(const uint8_t *key, const uint8_t *data, size_t length, uint8_t *signature) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto request = keys.signRequest();
    request.setKey(keyOf(key));
    request.setData({data, length});
    auto answered = request.send().wait();
    return answered.ok() ? take(answered.results().getSignature(), signature, kDesktopSignatureSize)
                         : static_cast<int>(answered.status());
  });
}

int desktopKeysAgree(const uint8_t *key, const uint8_t *peer, uint8_t *shared) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto request = keys.agreeRequest();
    request.setKey(keyOf(key));
    request.setPeer(keyOf(peer));
    auto answered = request.send().wait();
    return answered.ok() ? take(answered.results().getShared(), shared, kDesktopKeySize)
                         : static_cast<int>(answered.status());
  });
}

int desktopKeysRemove(const uint8_t *key) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto request = keys.removeApplicationKeyRequest();
    request.setKey(keyOf(key));
    return static_cast<int>(request.send().wait().status());
  });
}

int desktopKeysList(uint8_t *list, size_t *count) {
  return withAgent([&](rpc::Keys::Client &keys) {
    auto answered = keys.applicationKeysRequest().send().wait();
    if (!answered.ok()) {
      return static_cast<int>(answered.status());
    }
    *count = 0;
    for (auto key : answered.results().getKeys()) {
      if (*count == kDesktopMostKeys) {
        return EOVERFLOW;
      }
      if (auto error = take(key.getKey(), list + *count * kDesktopKeySize, kDesktopKeySize)) {
        return error;
      }
      ++*count;
    }
    return 0;
  });
}
