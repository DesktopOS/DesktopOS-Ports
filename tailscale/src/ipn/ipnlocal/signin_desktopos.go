package ipnlocal

import (
	"context"

	"tailscale.com/control/controlclient"
)

// StartSignIn is StartLoginInteractive for when no one asked to sign in. It
// does nothing when the control client has an auth key. The key would be used
// with no one there, so a device that the tailnet's administrator expired or
// removed would let itself back in, and a key good for one use might be used
// for a second.
func (b *LocalBackend) StartSignIn(ctx context.Context) error {
	b.mu.Lock()
	client, ok := b.cc.(*controlclient.Auto)
	b.mu.Unlock()
	if !ok || client.HasAuthKey() {
		return nil
	}
	return b.StartLoginInteractive(ctx)
}
