package main

// Netlink, as much of it as the agent speaks: messages of attributes, and requests whose answers are only whether they
// were done.

import (
	"encoding/binary"
	"errors"
	"syscall"
)

// The bit of an attribute's type that says it holds attributes, from <linux/netlink.h>.
const attributeNested = 0x8000

var errNetlink = errors.New("an unexpected answer")

// attribute is a netlink attribute of type `kind`, padded to the length the next one starts at.
func attribute(kind uint16, value []byte) []byte {
	out := binary.NativeEndian.AppendUint16(nil, uint16(4+len(value)))
	out = binary.NativeEndian.AppendUint16(out, kind)
	out = append(out, value...)
	for len(out)%4 != 0 {
		out = append(out, 0)
	}
	return out
}

// nested is an attribute that holds `attributes`.
func nested(kind uint16, attributes ...[]byte) []byte {
	var value []byte
	for _, each := range attributes {
		value = append(value, each...)
	}
	return attribute(kind|attributeNested, value)
}

// attributes calls `each` with every attribute in `message`, up to one that does not fit in it.
func attributes(message []byte, each func(kind uint16, value []byte)) {
	for len(message) >= 4 {
		length := int(binary.NativeEndian.Uint16(message))
		if length < 4 || length > len(message) {
			return
		}
		each(binary.NativeEndian.Uint16(message[2:])&^attributeNested, message[4:length])
		message = message[min((length+3)&^3, len(message)):]
	}
}

// netlinkMessage is a request of type `kind`, numbered `sequence`.
func netlinkMessage(kind, flags uint16, sequence uint32, body []byte) []byte {
	out := binary.NativeEndian.AppendUint32(nil, uint32(syscall.NLMSG_HDRLEN+len(body)))
	out = binary.NativeEndian.AppendUint16(out, kind)
	out = binary.NativeEndian.AppendUint16(out, syscall.NLM_F_REQUEST|flags)
	out = binary.NativeEndian.AppendUint32(out, sequence)
	out = binary.NativeEndian.AppendUint32(out, 0)
	return append(out, body...)
}

// netlinkRequest sends `messages`, of which `asking` ask to be answered (NLM_F_ACK), and waits for the answers. It
// returns the first error among them.
func netlinkRequest(socket int, messages []byte, asking int) error {
	if err := syscall.Sendto(socket, messages, 0, &syscall.SockaddrNetlink{Family: syscall.AF_NETLINK}); err != nil {
		return err
	}
	buffer := make([]byte, 16384)
	for asking > 0 {
		count, _, err := syscall.Recvfrom(socket, buffer, 0)
		if err == syscall.EINTR {
			continue
		}
		if err != nil {
			return err
		}
		answers, err := syscall.ParseNetlinkMessage(buffer[:count])
		if err != nil {
			return err
		}
		for _, answer := range answers {
			if answer.Header.Type != syscall.NLMSG_ERROR || len(answer.Data) < 4 {
				return errNetlink
			}
			if errno := -int32(binary.NativeEndian.Uint32(answer.Data)); errno != 0 {
				return syscall.Errno(errno)
			}
			asking--
		}
	}
	return nil
}
