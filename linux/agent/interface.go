package main

// Linux's network interface. Nothing passes through it: every address is routed to loopback, where the agent takes what
// is for elsewhere (steer.go). It is there because programs ask whether the computer has a network by looking for an
// interface other than loopback that is up, with an address: Chromium and Electron's programs are offline without one,
// GLib wants a default route too, and the C library's getaddrinfo finds no addresses of a family no interface has when
// asked for those the computer can use (AI_ADDRCONFIG). Linux has it only where it may reach a network.

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"net"
	"net/netip"
	"syscall"
)

const (
	interfaceName = "eth0"
	// What the kernel names the one it makes as it starts, which sends nowhere what it is given.
	interfaceMade = "dummy0"
	// The route for anything else, after the one to loopback, which every packet takes.
	interfaceMetric = 4096

	// From <linux/if_link.h>: no address of the kernel's choosing.
	generateNoAddress = "1"
)

// The interface's addresses, which are Linux's own as loopback's are: the first a host may give itself where it has
// IPv4 only by way of something else (RFC 7335), and a unique local one.
var (
	interfaceIPv4 = netip.MustParseAddr("192.0.0.2")
	interfaceIPv6 = netip.MustParseAddr("fd64:6573:6b74:6f70::2")
)

// addInterface brings up the interface, with its addresses and its routes.
func addInterface() error {
	socket, err := syscall.Socket(syscall.AF_NETLINK, syscall.SOCK_RAW|syscall.SOCK_CLOEXEC, syscall.NETLINK_ROUTE)
	if err != nil {
		return err
	}
	defer syscall.Close(socket)
	sequence := uint32(0)
	request := func(kind, flags uint16, body []byte) error {
		sequence++
		return netlinkRequest(socket, netlinkMessage(kind, syscall.NLM_F_ACK|flags, sequence, body), 1)
	}
	number := func(value uint32) []byte {
		return binary.NativeEndian.AppendUint32(nil, value)
	}
	const adding = syscall.NLM_F_CREATE | syscall.NLM_F_EXCL

	found, err := net.InterfaceByName(interfaceMade)
	if err != nil {
		return err
	}
	if err := writeFile("/proc/sys/net/ipv6/conf/"+interfaceMade+"/addr_gen_mode", generateNoAddress); err != nil {
		return err
	}
	index := uint32(found.Index)
	// struct ifinfomsg: the interface, its flags and those to change. Its name has to change before it is up.
	link := make([]byte, syscall.SizeofIfInfomsg)
	binary.NativeEndian.PutUint32(link[4:], index)
	if err := request(syscall.RTM_NEWLINK, 0,
		append(bytes.Clone(link), attribute(syscall.IFLA_IFNAME, terminated(interfaceName))...)); err != nil {
		return fmt.Errorf("naming %s: %w", interfaceName, err)
	}
	binary.NativeEndian.PutUint32(link[8:], syscall.IFF_UP)
	binary.NativeEndian.PutUint32(link[12:], syscall.IFF_UP)
	if err := request(syscall.RTM_NEWLINK, 0, link); err != nil {
		return fmt.Errorf("bringing up %s: %w", interfaceName, err)
	}

	for _, each := range []struct {
		family  byte
		address netip.Addr
	}{{syscall.AF_INET, interfaceIPv4}, {syscall.AF_INET6, interfaceIPv6}} {
		// struct ifaddrmsg: the family, the whole address as its prefix, no flags, the widest scope, the interface.
		own := each.address.AsSlice()
		address := append([]byte{each.family, byte(len(own) * 8), 0, syscall.RT_SCOPE_UNIVERSE}, number(index)...)
		address = append(address, attribute(syscall.IFA_LOCAL, own)...)
		address = append(address, attribute(syscall.IFA_ADDRESS, own)...)
		if err := request(syscall.RTM_NEWADDR, adding, address); err != nil {
			return fmt.Errorf("giving %s %s: %w", interfaceName, each.address, err)
		}
		// struct rtmsg: the family, no prefix, the main table, a route to what is on the interface.
		route := []byte{each.family, 0, 0, 0, syscall.RT_TABLE_MAIN, syscall.RTPROT_STATIC, syscall.RT_SCOPE_LINK,
			syscall.RTN_UNICAST, 0, 0, 0, 0}
		route = append(route, attribute(syscall.RTA_OIF, number(index))...)
		route = append(route, attribute(syscall.RTA_PRIORITY, number(interfaceMetric))...)
		if err := request(syscall.RTM_NEWROUTE, adding, route); err != nil {
			return fmt.Errorf("routing to %s: %w", interfaceName, err)
		}
	}
	return nil
}
