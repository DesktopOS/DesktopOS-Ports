// The key agent as cgo sees it, over the Keys interface.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Keys, the secrets they agree on, and the program's secrets are all of one size.
enum { kDesktopKeySize = 32, kDesktopSignatureSize = 64, kDesktopMostKeys = 64 };

// Each opens the agent anew, and waits until the person has typed the password that its store is
// encrypted under. Each returns an errno value, or zero: EACCES for a program the agent keeps
// nothing for, which is any that another program started, and ENOENT for a key it does not have.

int desktopKeysSecret(const char *name, uint8_t *secret);

// A new key, as its public half: X25519 if it `agrees`, and otherwise Ed25519, which signs.
int desktopKeysMake(bool agrees, const char *label, uint8_t *key);
int desktopKeysSign(const uint8_t *key, const uint8_t *data, size_t length, uint8_t *signature);
int desktopKeysAgree(const uint8_t *key, const uint8_t *peer, uint8_t *shared);
int desktopKeysRemove(const uint8_t *key);

// The program's keys, one after the other, in `keys`, which has room for kDesktopMostKeys.
int desktopKeysList(uint8_t *keys, size_t *count);

#ifdef __cplusplus
}
#endif
