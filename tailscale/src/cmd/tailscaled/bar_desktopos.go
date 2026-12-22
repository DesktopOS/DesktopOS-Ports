package main

import (
	"cmp"
	"context"
	"fmt"
	"slices"
	"strings"
	"time"

	"tailscale.com/client/local"
	"tailscale.com/ipn"
	"tailscale.com/ipn/ipnext"
	"tailscale.com/ipn/ipnstate"
	"tailscale.com/tailcfg"
	"tailscale.com/types/logger"
	"tailscale.com/util/desktopbar"
	"tailscale.com/util/syspolicy/policyclient"
)

const barName = "desktopos-bar"

// The most devices the menu lists, which keeps the item within one message.
const mostDevices = 75

// The Settings page that turns Tailscale on and signs in to it.
const settingsPage = "settings:vpn"

func init() {
	ipnext.RegisterExtension(barName, func(logf logger.Logf, _ ipnext.SafeBackend) (ipnext.Extension, error) {
		return &barItem{logf: logger.WithPrefix(logf, barName+": ")}, nil
	})
}

// barItem is Tailscale on DesktopOS's bar: the daemon's state, this device and
// the tailnet's others with their addresses to copy, the accounts to switch
// between and the DNS and subnet settings. It reads them as the command does,
// through the local API, and follows their changes. It sends files to devices,
// and says which have arrived.
type barItem struct {
	logf    logger.Logf
	cancel  context.CancelFunc
	changed chan struct{} // has a message when the item is to be published again
	files   transfers
}

func (b *barItem) Name() string { return barName }

func (b *barItem) Init(ipnext.Host) error {
	ctx, cancel := context.WithCancel(context.Background())
	b.cancel = cancel
	go b.run(ctx)
	return nil
}

func (b *barItem) Shutdown() error {
	b.cancel()
	return nil
}

func (b *barItem) run(ctx context.Context) {
	if err := desktopbar.Start(); err != nil {
		b.logf("not on the bar: %v", err)
		return
	}
	lc := &local.Client{Socket: args.socketpath, UseSocketOnly: true}
	b.changed = make(chan struct{}, 1)
	go b.act(ctx, lc)
	for {
		if err := b.follow(ctx, lc); err != nil {
			b.logf("[v1] following the daemon: %v", err)
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(time.Second):
		}
	}
}

// follow publishes the item again after each change the daemon reports, at most
// once a second.
func (b *barItem) follow(ctx context.Context, lc *local.Client) error {
	watcher, err := lc.WatchIPNBus(ctx, ipn.NotifyInitialState)
	if err != nil {
		return err
	}
	defer watcher.Close()
	ended := make(chan error, 1)
	go func() {
		for {
			n, err := watcher.Next()
			if err != nil {
				ended <- err
				return
			}
			b.files.received(n.IncomingFiles)
			b.wake()
		}
	}()
	for {
		select {
		case <-ctx.Done():
			return nil
		case err := <-ended:
			return err
		case <-b.changed:
		}
		if err := b.publish(ctx, lc); err != nil {
			b.logf("reading the daemon's state: %v", err)
		}
		select {
		case <-ctx.Done():
			return nil
		case <-time.After(time.Second):
		}
	}
}

// wake has follow publish the item again.
func (b *barItem) wake() {
	select {
	case b.changed <- struct{}{}:
	default:
	}
}

func (b *barItem) publish(ctx context.Context, lc *local.Client) error {
	status, err := lc.Status(ctx)
	if err != nil {
		return err
	}
	prefs, err := lc.GetPrefs(ctx)
	if err != nil {
		return err
	}
	current, profiles, err := lc.ProfileStatus(ctx)
	if err != nil {
		return err
	}
	desktopbar.Publish(barState(status, prefs, current, profiles, b.files.entries()))
	return nil
}

// act does what each action chosen asks.
func (b *barItem) act(ctx context.Context, lc *local.Client) {
	for {
		entry, err := desktopbar.Next()
		if err != nil {
			b.logf("%v", err)
			continue
		}
		if err := b.do(ctx, lc, entry); err != nil {
			b.logf("doing %s: %v", entry, err)
		}
	}
}

func (b *barItem) do(ctx context.Context, lc *local.Client, entry string) error {
	edit := func(mp *ipn.MaskedPrefs) error {
		_, err := lc.EditPrefs(ctx, mp)
		return err
	}
	switch entry {
	case "connect", "disconnect":
		return edit(&ipn.MaskedPrefs{Prefs: ipn.Prefs{WantRunning: entry == "connect"}, WantRunningSet: true})
	case "dns", "subnets":
		prefs, err := lc.GetPrefs(ctx)
		if err != nil {
			return err
		}
		if entry == "dns" {
			return edit(&ipn.MaskedPrefs{Prefs: ipn.Prefs{CorpDNS: !prefs.CorpDNS}, CorpDNSSet: true})
		}
		return edit(&ipn.MaskedPrefs{Prefs: ipn.Prefs{RouteAll: !prefs.RouteAll}, RouteAllSet: true})
	}
	if profile, ok := strings.CutPrefix(entry, "account:"); ok {
		return lc.SwitchProfile(ctx, ipn.ProfileID(profile))
	}
	if device, ok := strings.CutPrefix(entry, "send:"); ok {
		// The menu answers while the dialog is open and the file on its way.
		go b.send(ctx, lc, tailcfg.StableNodeID(device))
		return nil
	}
	return fmt.Errorf("no such entry")
}

// barState is the item: its icon, and the menu that it opens with the menus
// that one opens. files are the entries for the files sent and received.
func barState(status *ipnstate.Status, prefs *ipn.Prefs, current ipn.LoginProfile, profiles []ipn.LoginProfile, files []desktopbar.Entry) desktopbar.State {
	state := desktopbar.State{Name: "Tailscale", Icon: "disconnected"}
	running := status.BackendState == ipn.Running.String()
	var said string
	switch status.BackendState {
	case ipn.Running.String():
		said = "Connected"
		state.Icon = "connected"
		state.Tooltip = "Tailscale: connected"
		if status.CurrentTailnet != nil && status.CurrentTailnet.Name != "" {
			state.Tooltip = "Tailscale: connected to " + status.CurrentTailnet.Name
		}
	case ipn.Starting.String():
		said = "Connecting…"
	case ipn.Stopped.String():
		said = "Disconnected"
	case ipn.NeedsLogin.String():
		said = "Signed out"
	case ipn.NeedsMachineAuth.String():
		said = "Waiting for the tailnet's administrator to approve this device"
	default:
		said = "Starting…"
	}
	if state.Tooltip == "" {
		state.Tooltip = "Tailscale: " + strings.ToLower(strings.TrimSuffix(said, "…"))
	}

	main := []desktopbar.Entry{note("state", said)}
	switch status.BackendState {
	case ipn.NeedsLogin.String():
		main = append(main, link("sign-in", "Sign In…", settingsPage))
	case ipn.Stopped.String():
		main = append(main, action("connect", "Connect"))
	case ipn.Running.String(), ipn.Starting.String():
		main = append(main, action("disconnect", "Disconnect"))
	}
	main = append(main, separator("connection"))
	if len(files) > 0 {
		main = append(append(main, files...), separator("files"))
	}

	menus := []desktopbar.Menu{{ID: "main"}}
	self := status.Self
	if running && self != nil && len(self.TailscaleIPs) > 0 {
		main = append(main, desktopbar.Entry{
			Kind: desktopbar.Submenu, ID: "self", Label: "This Device: " + nameOf(self),
			Detail: self.TailscaleIPs[0].String(), Value: "self",
		})
		menus = append(menus, desktopbar.Menu{ID: "self", Entries: copies("self", self)})
	} else {
		main = append(main, note("self", "This Device: not connected"))
	}

	devices, deviceMenus := devicesMenu(status)
	if running && len(deviceMenus) > 0 {
		online := 0
		for _, peer := range status.Peer {
			if peer.Online && peer.Location == nil {
				online++
			}
		}
		main = append(main, desktopbar.Entry{
			Kind: desktopbar.Submenu, ID: "devices", Label: "Network Devices",
			Detail: fmt.Sprintf("%d online", online), Value: "devices",
		})
		menus = append(menus, desktopbar.Menu{ID: "devices", Entries: devices})
		menus = append(menus, deviceMenus...)
	} else {
		main = append(main, note("devices", "Network Devices"))
	}

	if len(profiles) > 0 {
		main = append(main, desktopbar.Entry{
			Kind: desktopbar.Submenu, ID: "accounts", Label: "Account", Detail: current.Name, Value: "accounts",
		})
		var accounts []desktopbar.Entry
		for _, profile := range profiles {
			entry := action("account:"+string(profile.ID), accountName(profile))
			if profile.ID == current.ID {
				entry.Mark = desktopbar.Radio
			}
			accounts = append(accounts, entry)
		}
		menus = append(menus, desktopbar.Menu{ID: "accounts", Entries: accounts})
	}

	dns := action("dns", "Use Tailscale DNS")
	subnets := action("subnets", "Use Tailscale Subnets")
	if prefs.CorpDNS {
		dns.Mark = desktopbar.Check
	}
	if prefs.RouteAll {
		subnets.Mark = desktopbar.Check
	}
	main = append(main, separator("settings"), dns, subnets, separator("pages"),
		link("admin", "Admin Console…", prefs.AdminPageURL(policyclient.NoPolicyClient{})),
		link("vpn-settings", "VPN Settings…", settingsPage))
	menus[0].Entries = main
	state.Menus = menus
	return state
}

// devicesMenu lists the other devices: the person's own, then others' by
// owner, then tagged ones, each by name, and makes each one's menu. Mullvad's
// exit nodes are left out, as they are not devices of the tailnet.
func devicesMenu(status *ipnstate.Status) (entries []desktopbar.Entry, menus []desktopbar.Menu) {
	var mine tailcfg.UserID
	if status.Self != nil {
		mine = status.Self.UserID
	}
	groups := map[string][]*ipnstate.PeerStatus{}
	var others []string
	for _, peer := range status.Peer {
		if peer.Location != nil {
			continue
		}
		group := ""
		switch {
		case peer.Tags != nil && peer.Tags.Len() > 0:
			group = "Tagged Devices"
		case peer.UserID == mine:
			group = "My Devices"
		default:
			group = ownerOf(status, peer.UserID)
			if _, ok := groups[group]; !ok {
				others = append(others, group)
			}
		}
		groups[group] = append(groups[group], peer)
	}
	slices.Sort(others)
	order := append(append([]string{"My Devices"}, others...), "Tagged Devices")

	listed, unlisted := 0, 0
	for _, group := range order {
		peers := groups[group]
		if len(peers) == 0 {
			continue
		}
		slices.SortFunc(peers, func(a, b *ipnstate.PeerStatus) int {
			return cmp.Compare(strings.ToLower(nameOf(a)), strings.ToLower(nameOf(b)))
		})
		if len(entries) > 0 {
			entries = append(entries, separator("group-"+group))
		}
		entries = append(entries, note("heading-"+group, group))
		for _, peer := range peers {
			if listed == mostDevices {
				unlisted++
				continue
			}
			id := fmt.Sprintf("device-%d", listed)
			listed++
			detail := "Offline"
			if peer.Online {
				detail = "Online"
			}
			entries = append(entries, desktopbar.Entry{
				Kind: desktopbar.Submenu, ID: id, Label: nameOf(peer), Detail: detail, Value: id,
			})
			menus = append(menus, desktopbar.Menu{ID: id, Entries: append(sends(peer, mine), copies(id, peer)...)})
		}
	}
	if unlisted > 0 {
		entries = append(entries, separator("unlisted"), note("more", fmt.Sprintf("%d more not listed", unlisted)))
	}
	return entries, menus
}

// sends are the entries that send a device a file: none for one that takes no
// files from this one, and one that cannot be chosen while a device of the
// person's own is offline.
func sends(peer *ipnstate.PeerStatus, mine tailcfg.UserID) []desktopbar.Entry {
	send := action("send:"+string(peer.ID), "Send File…")
	switch peer.TaildropTarget {
	case ipnstate.TaildropTargetAvailable:
	case ipnstate.TaildropTargetOffline:
		if peer.UserID != mine {
			return nil
		}
		send.Disabled = true
	default:
		return nil
	}
	return []desktopbar.Entry{send, separator("sending")}
}

// copies are the entries that copy a device's addresses and name.
func copies(id string, peer *ipnstate.PeerStatus) []desktopbar.Entry {
	var entries []desktopbar.Entry
	for _, address := range peer.TailscaleIPs {
		kind := "IPv4"
		if address.Is6() {
			kind = "IPv6"
		}
		entries = append(entries, desktopbar.Entry{
			Kind: desktopbar.Copy, ID: id + "-" + kind, Label: address.String(), Detail: kind, Value: address.String(),
		})
	}
	if name := strings.TrimSuffix(peer.DNSName, "."); name != "" {
		entries = append(entries, desktopbar.Entry{
			Kind: desktopbar.Copy, ID: id + "-name", Label: name, Detail: "Name", Value: name,
		})
	}
	return entries
}

// nameOf is a device's name in the tailnet: the first label of its MagicDNS
// name, or the host name it reports.
func nameOf(peer *ipnstate.PeerStatus) string {
	if name, _, _ := strings.Cut(peer.DNSName, "."); name != "" {
		return name
	}
	return peer.HostName
}

func ownerOf(status *ipnstate.Status, id tailcfg.UserID) string {
	if user, ok := status.User[id]; ok {
		return cmp.Or(user.DisplayName, user.LoginName)
	}
	return "Other Devices"
}

// accountName is an account's login name, with its tailnet's name where that
// is another.
func accountName(profile ipn.LoginProfile) string {
	tailnet := profile.NetworkProfile.DisplayNameOrDefault()
	if profile.NetworkProfile.DomainName == "" || strings.EqualFold(profile.Name, tailnet) {
		return profile.Name
	}
	return profile.Name + " (" + tailnet + ")"
}

func note(id, label string) desktopbar.Entry {
	return desktopbar.Entry{ID: id, Label: label, Disabled: true}
}

func action(id, label string) desktopbar.Entry {
	return desktopbar.Entry{ID: id, Label: label}
}

func separator(id string) desktopbar.Entry {
	return desktopbar.Entry{Kind: desktopbar.Separator, ID: id}
}

func link(id, label, url string) desktopbar.Entry {
	return desktopbar.Entry{Kind: desktopbar.Link, ID: id, Label: label, Value: url}
}
