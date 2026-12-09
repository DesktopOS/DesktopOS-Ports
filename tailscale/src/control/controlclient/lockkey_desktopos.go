package controlclient

import "tailscale.com/types/key"

// newLockKey makes the device's tailnet-lock key, and remembers it at once
// rather than when signing in succeeds. The key agent holds the key, so one that
// was made and dropped at each try would stay there.
func (c *Direct) newLockKey() (key.TLPrivate, error) {
	made, err := key.NewDeviceTL()
	if err != nil {
		return key.TLPrivate{}, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	persist := c.persist.AsStruct()
	persist.NetworkLockKey = made
	c.persist = persist.View()
	return made, nil
}
