#!/usr/bin/env python3
"""Probe Moonshot through QEMU's socket/UDP netdev.

This is not host OS networking: it sends and receives raw Ethernet frames over
QEMU's `-netdev socket,udp=...,localaddr=...` path. The default ports match
`make run-net-rx`, where this script sends to QEMU on 127.0.0.1:5555 and
receives guest frames on 127.0.0.1:5556.
"""

import argparse
import socket
import struct
import time


ETHERTYPE_IPV4 = 0x0800
ETHERTYPE_ARP = 0x0806
IPV4_PROTOCOL_TCP = 6

ARP_REQUEST = 1
ARP_REPLY = 2

TCP_FLAG_FIN = 0x01
TCP_FLAG_SYN = 0x02
TCP_FLAG_RST = 0x04
TCP_FLAG_PSH = 0x08
TCP_FLAG_ACK = 0x10
TCP_FLAG_URG = 0x20


def parse_mac(text):
    parts = text.split(":")
    if len(parts) != 6:
        raise argparse.ArgumentTypeError("MAC must have six colon-separated bytes")
    try:
        return bytes(int(part, 16) for part in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("MAC bytes must be hexadecimal") from exc


def format_mac(mac):
    return ":".join(f"{byte:02x}" for byte in mac)


def parse_ipv4(text):
    parts = text.split(".")
    if len(parts) != 4:
        raise argparse.ArgumentTypeError("IPv4 address must have four dotted octets")
    try:
        octets = bytes(int(part, 10) for part in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("IPv4 octets must be decimal bytes") from exc
    if len(octets) != 4:
        raise argparse.ArgumentTypeError("IPv4 octets must fit in bytes")
    return octets


def format_ipv4(addr):
    return ".".join(str(byte) for byte in addr)


def ones_complement_checksum(data):
    if len(data) % 2:
        data += b"\x00"
    total = 0
    for index in range(0, len(data), 2):
        total += (data[index] << 8) | data[index + 1]
        total = (total & 0xffff) + (total >> 16)
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return (~total) & 0xffff


def ethernet_frame(dst, src, ethertype, payload):
    frame = dst + src + struct.pack("!H", ethertype) + payload
    if len(frame) < 60:
        frame += bytes(60 - len(frame))
    return frame


def arp_packet(opcode, sender_mac, sender_ip, target_mac, target_ip):
    return struct.pack(
        "!HHBBH6s4s6s4s",
        1,
        ETHERTYPE_IPV4,
        6,
        4,
        opcode,
        sender_mac,
        sender_ip,
        target_mac,
        target_ip,
    )


def build_arp_request(src_mac, sender_ip, target_ip):
    payload = arp_packet(ARP_REQUEST, src_mac, sender_ip, bytes(6), target_ip)
    return ethernet_frame(b"\xff" * 6, src_mac, ETHERTYPE_ARP, payload)


HTTP_GET_PAYLOAD = b"GET / HTTP/1.1\r\nHost: moonshot\r\nConnection: close\r\n\r\n"


def build_tcp_frame(src_mac, dst_mac, src_ip, dst_ip, src_port, dst_port, seq, ack, flags, payload=b""):
    tcp_without_checksum = struct.pack(
        "!HHIIBBHHH",
        src_port,
        dst_port,
        seq,
        ack,
        5 << 4,
        flags,
        4096,
        0,
        0,
    ) + payload
    pseudo_header = src_ip + dst_ip + struct.pack("!BBH", 0, IPV4_PROTOCOL_TCP, len(tcp_without_checksum))
    tcp_checksum = ones_complement_checksum(pseudo_header + tcp_without_checksum)
    tcp_header = tcp_without_checksum[:16] + struct.pack("!H", tcp_checksum) + tcp_without_checksum[18:]

    total_length = 20 + len(tcp_header)
    ipv4_without_checksum = struct.pack(
        "!BBHHHBBH4s4s",
        0x45,
        0,
        total_length,
        0x1234,
        0,
        64,
        IPV4_PROTOCOL_TCP,
        0,
        src_ip,
        dst_ip,
    )
    ipv4_checksum = ones_complement_checksum(ipv4_without_checksum)
    ipv4_header = ipv4_without_checksum[:10] + struct.pack("!H", ipv4_checksum) + ipv4_without_checksum[12:]
    return ethernet_frame(dst_mac, src_mac, ETHERTYPE_IPV4, ipv4_header + tcp_header)


def build_tcp_syn(src_mac, dst_mac, src_ip, dst_ip, src_port, dst_port, seq):
    return build_tcp_frame(src_mac, dst_mac, src_ip, dst_ip, src_port, dst_port, seq, 0, TCP_FLAG_SYN)


def parse_ethernet(frame):
    if len(frame) < 14:
        return None
    return {
        "dst": frame[0:6],
        "src": frame[6:12],
        "ethertype": struct.unpack("!H", frame[12:14])[0],
        "payload": frame[14:],
    }


def parse_arp(payload):
    if len(payload) < 28:
        return None
    htype, ptype, hlen, plen, opcode = struct.unpack("!HHBBH", payload[:8])
    if htype != 1 or ptype != ETHERTYPE_IPV4 or hlen != 6 or plen != 4:
        return None
    return {
        "opcode": opcode,
        "sender_mac": payload[8:14],
        "sender_ip": payload[14:18],
        "target_mac": payload[18:24],
        "target_ip": payload[24:28],
    }


def parse_ipv4_packet(payload):
    if len(payload) < 20:
        return None
    version = payload[0] >> 4
    ihl = (payload[0] & 0x0f) * 4
    if version != 4 or ihl < 20 or len(payload) < ihl:
        return None
    total_length = struct.unpack("!H", payload[2:4])[0]
    if total_length < ihl or len(payload) < total_length:
        return None
    header = payload[:ihl]
    return {
        "src": payload[12:16],
        "dst": payload[16:20],
        "protocol": payload[9],
        "checksum_ok": ones_complement_checksum(header) == 0,
        "payload": payload[ihl:total_length],
        "total_length": total_length,
    }


def parse_tcp_segment(ipv4, src_ip, dst_ip):
    payload = ipv4["payload"]
    if len(payload) < 20:
        return None
    data_offset = (payload[12] >> 4) * 4
    if data_offset < 20 or len(payload) < data_offset:
        return None
    segment = payload[:]
    pseudo_header = src_ip + dst_ip + struct.pack("!BBH", 0, IPV4_PROTOCOL_TCP, len(segment))
    return {
        "src_port": struct.unpack("!H", payload[0:2])[0],
        "dst_port": struct.unpack("!H", payload[2:4])[0],
        "seq": struct.unpack("!I", payload[4:8])[0],
        "ack": struct.unpack("!I", payload[8:12])[0],
        "flags": payload[13],
        "checksum": struct.unpack("!H", payload[16:18])[0],
        "checksum_ok": ones_complement_checksum(pseudo_header + segment) == 0,
        "payload": payload[data_offset:],
        "payload_length": len(payload) - data_offset,
    }


def flags_text(flags):
    names = []
    if flags & TCP_FLAG_FIN:
        names.append("FIN")
    if flags & TCP_FLAG_SYN:
        names.append("SYN")
    if flags & TCP_FLAG_RST:
        names.append("RST")
    if flags & TCP_FLAG_PSH:
        names.append("PSH")
    if flags & TCP_FLAG_ACK:
        names.append("ACK")
    if flags & TCP_FLAG_URG:
        names.append("URG")
    return "|".join(names) if names else "none"


def describe_frame(frame):
    eth = parse_ethernet(frame)
    if eth is None:
        print(f"RX short Ethernet frame len={len(frame)}")
        return {"kind": "short"}

    print(
        f"RX Ethernet dst={format_mac(eth['dst'])} src={format_mac(eth['src'])} "
        f"ethertype=0x{eth['ethertype']:04x} len={len(frame)}"
    )
    if eth["ethertype"] == ETHERTYPE_ARP:
        arp = parse_arp(eth["payload"])
        if arp is None:
            print("  ARP parse failed")
            return {"kind": "arp-bad", "eth": eth}
        print(
            f"  ARP opcode={arp['opcode']} sender={format_mac(arp['sender_mac'])}/"
            f"{format_ipv4(arp['sender_ip'])} target={format_mac(arp['target_mac'])}/"
            f"{format_ipv4(arp['target_ip'])}"
        )
        return {"kind": "arp", "eth": eth, "arp": arp}

    if eth["ethertype"] == ETHERTYPE_IPV4:
        ipv4 = parse_ipv4_packet(eth["payload"])
        if ipv4 is None:
            print("  IPv4 parse failed")
            return {"kind": "ipv4-bad", "eth": eth}
        print(
            f"  IPv4 src={format_ipv4(ipv4['src'])} dst={format_ipv4(ipv4['dst'])} "
            f"protocol={ipv4['protocol']} checksum_ok={ipv4['checksum_ok']}"
        )
        if ipv4["protocol"] == IPV4_PROTOCOL_TCP:
            tcp = parse_tcp_segment(ipv4, ipv4["src"], ipv4["dst"])
            if tcp is None:
                print("  TCP parse failed")
                return {"kind": "tcp-bad", "eth": eth, "ipv4": ipv4}
            print(
                f"  TCP {tcp['src_port']} -> {tcp['dst_port']} flags={flags_text(tcp['flags'])} "
                f"seq=0x{tcp['seq']:08x} ack=0x{tcp['ack']:08x} "
                f"payload_len={tcp['payload_length']} checksum=0x{tcp['checksum']:04x} "
                f"checksum_ok={tcp['checksum_ok']}"
            )
            return {"kind": "tcp", "eth": eth, "ipv4": ipv4, "tcp": tcp}
        return {"kind": "ipv4", "eth": eth, "ipv4": ipv4}

    return {"kind": "ethernet", "eth": eth}


def receive_until(sock, deadline):
    decoded = []
    while time.monotonic() < deadline:
        remaining = max(0.0, deadline - time.monotonic())
        sock.settimeout(min(0.25, remaining))
        try:
            frame, addr = sock.recvfrom(4096)
        except socket.timeout:
            continue
        print(f"RX datagram from {addr[0]}:{addr[1]}")
        decoded.append(describe_frame(frame))
    return decoded


def main():
    parser = argparse.ArgumentParser(description="Probe Moonshot's QEMU socket-netdev protocol path.")
    parser.add_argument("--qemu-host", default="127.0.0.1")
    parser.add_argument("--qemu-port", type=int, default=5555)
    parser.add_argument("--local-host", default="127.0.0.1")
    parser.add_argument("--local-port", type=int, default=5556)
    parser.add_argument("--probe-mac", type=parse_mac, default=parse_mac("02:4d:53:52:58:01"))
    parser.add_argument("--moonshot-mac", type=parse_mac, default=parse_mac("52:54:00:12:34:56"))
    parser.add_argument("--sender-ip", type=parse_ipv4, default=parse_ipv4("10.0.2.2"))
    parser.add_argument("--target-ip", type=parse_ipv4, default=parse_ipv4("10.0.2.15"))
    parser.add_argument("--src-port", type=int, default=40000)
    parser.add_argument("--dst-port", type=int, default=80)
    parser.add_argument("--seq", type=lambda value: int(value, 0), default=0x01020304)
    parser.add_argument("--timeout", type=float, default=1.0)
    args = parser.parse_args()

    qemu_addr = (args.qemu_host, args.qemu_port)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((args.local_host, args.local_port))

        print(
            f"QEMU socket-netdev probe: local {args.local_host}:{args.local_port} -> "
            f"{args.qemu_host}:{args.qemu_port}"
        )
        print(
            f"Probe MAC/IP {format_mac(args.probe_mac)}/{format_ipv4(args.sender_ip)} "
            f"target {format_ipv4(args.target_ip)}"
        )

        arp_request = build_arp_request(args.probe_mac, args.sender_ip, args.target_ip)
        print("TX ARP request")
        sock.sendto(arp_request, qemu_addr)
        decoded = receive_until(sock, time.monotonic() + args.timeout)

        arp_reply = None
        for frame in decoded:
            arp = frame.get("arp")
            if (
                frame.get("kind") == "arp"
                and arp["opcode"] == ARP_REPLY
                and arp["sender_ip"] == args.target_ip
                and arp["target_ip"] == args.sender_ip
                and arp["target_mac"] == args.probe_mac
            ):
                arp_reply = arp
                break

        discovered_mac = arp_reply["sender_mac"] if arp_reply is not None else args.moonshot_mac
        print(
            "PASS ARP request produced Moonshot reply"
            if arp_reply is not None and arp_reply["sender_mac"] == discovered_mac
            else "FAIL ARP request did not produce expected Moonshot reply"
        )
        print(f"Using destination MAC for TCP SYN: {format_mac(discovered_mac)}")

        tcp_syn = build_tcp_syn(
            args.probe_mac,
            discovered_mac,
            args.sender_ip,
            args.target_ip,
            args.src_port,
            args.dst_port,
            args.seq,
        )
        print("TX IPv4/TCP SYN")
        sock.sendto(tcp_syn, qemu_addr)
        decoded = receive_until(sock, time.monotonic() + args.timeout)

        syn_ack = None
        for frame in decoded:
            ipv4 = frame.get("ipv4")
            tcp = frame.get("tcp")
            if (
                frame.get("kind") == "tcp"
                and ipv4["src"] == args.target_ip
                and ipv4["dst"] == args.sender_ip
                and ipv4["checksum_ok"]
                and tcp["src_port"] == args.dst_port
                and tcp["dst_port"] == args.src_port
                and (tcp["flags"] & (TCP_FLAG_SYN | TCP_FLAG_ACK)) == (TCP_FLAG_SYN | TCP_FLAG_ACK)
                and tcp["checksum_ok"]
            ):
                syn_ack = frame
                break

        if syn_ack is None:
            print("FAIL TCP SYN did not produce valid SYN-ACK")
            raise SystemExit(1)

        print("PASS TCP SYN produced valid SYN-ACK")

        moonshot_seq_next = syn_ack["tcp"]["seq"] + 1
        probe_seq_next = args.seq + 1
        final_ack = build_tcp_frame(
            args.probe_mac,
            discovered_mac,
            args.sender_ip,
            args.target_ip,
            args.src_port,
            args.dst_port,
            probe_seq_next,
            moonshot_seq_next,
            TCP_FLAG_ACK,
        )
        print(
            "TX final ACK "
            f"seq=0x{probe_seq_next:08x} ack=0x{moonshot_seq_next:08x}"
        )
        sock.sendto(final_ack, qemu_addr)
        print("PASS final ACK sent")
        decoded = receive_until(sock, time.monotonic() + min(args.timeout, 0.25))
        if decoded:
            print("Observed frame(s) after final ACK")

        http_segment = build_tcp_frame(
            args.probe_mac,
            discovered_mac,
            args.sender_ip,
            args.target_ip,
            args.src_port,
            args.dst_port,
            probe_seq_next,
            moonshot_seq_next,
            TCP_FLAG_PSH | TCP_FLAG_ACK,
            HTTP_GET_PAYLOAD,
        )
        print(
            "TX HTTP GET segment "
            f"seq=0x{probe_seq_next:08x} ack=0x{moonshot_seq_next:08x} "
            f"payload_len={len(HTTP_GET_PAYLOAD)}"
        )
        sock.sendto(http_segment, qemu_addr)
        print("PASS HTTP GET segment sent")
        decoded = receive_until(sock, time.monotonic() + args.timeout * 2.0)

        expected_ack = probe_seq_next + len(HTTP_GET_PAYLOAD)
        tcp_ack = None
        http_response = None
        for frame in decoded:
            ipv4 = frame.get("ipv4")
            tcp = frame.get("tcp")
            if (
                frame.get("kind") == "tcp"
                and ipv4["src"] == args.target_ip
                and ipv4["dst"] == args.sender_ip
                and ipv4["checksum_ok"]
                and tcp["src_port"] == args.dst_port
                and tcp["dst_port"] == args.src_port
                and (tcp["flags"] & TCP_FLAG_ACK) == TCP_FLAG_ACK
                and tcp["checksum_ok"]
                and tcp["ack"] == expected_ack
            ):
                if tcp["payload_length"] == 0 and tcp_ack is None:
                    tcp_ack = frame
                if tcp["payload_length"] > 0 and http_response is None:
                    http_response = frame

        if tcp_ack is None:
            print("FAIL HTTP GET did not produce expected Moonshot TCP ACK")
            raise SystemExit(1)

        print("PASS HTTP GET produced Moonshot TCP ACK response")

        if http_response is None:
            print("FAIL HTTP response TCP payload not received")
            raise SystemExit(1)

        print("PASS HTTP response TCP payload received")
        response_tcp = http_response["tcp"]
        response_payload = response_tcp["payload"]
        content_ok = (
            b"HTTP/1.1 200 OK" in response_payload
            and b"host=moonshot" in response_payload
            and b"path=/" in response_payload
        )
        if content_ok:
            print("PASS HTTP response content matches expected basics")
        else:
            print("FAIL HTTP response content did not match expected basics")
            print(f"  payload={response_payload!r}")
            raise SystemExit(1)

        response_ack = (response_tcp["seq"] + response_tcp["payload_length"]) & 0xffffffff
        response_final_ack = build_tcp_frame(
            args.probe_mac,
            discovered_mac,
            args.sender_ip,
            args.target_ip,
            args.src_port,
            args.dst_port,
            expected_ack,
            response_ack,
            TCP_FLAG_ACK,
        )
        print(
            "TX ACK for HTTP response "
            f"seq=0x{expected_ack:08x} ack=0x{response_ack:08x} "
            f"payload_len={response_tcp['payload_length']}"
        )
        sock.sendto(response_final_ack, qemu_addr)
        print("PASS final ACK for HTTP response sent")

    if arp_reply is None:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
