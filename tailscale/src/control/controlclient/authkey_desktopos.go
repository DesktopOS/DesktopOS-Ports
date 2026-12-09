package controlclient

// HasAuthKey reports whether the client was given a key to sign in with. It
// keeps the key, and uses it each time it signs in.
func (c *Auto) HasAuthKey() bool {
	c.direct.mu.Lock()
	defer c.direct.mu.Unlock()
	return c.direct.authKey != ""
}
