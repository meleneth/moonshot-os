#!/usr/bin/env python3
import argparse
import socket

DEFAULT_HTTP_LINE = "GET http://net/index.html?foo=bar;baz=bam"


def parse_mac(text):
    parts = text.split(":")
    if len(parts) != 6:
        raise argparse.ArgumentTypeError("MAC must have six colon-separated bytes")
    try:
        return bytes(int(part, 16) for part in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("MAC bytes must be hexadecimal") from exc


def main():
    parser = argparse.ArgumentParser(description="Inject one raw Ethernet frame through QEMU's UDP socket netdev.")
    parser.add_argument("--qemu-host", default="127.0.0.1")
    parser.add_argument("--qemu-port", type=int, default=5555)
    parser.add_argument("--local-host", default="127.0.0.1")
    parser.add_argument("--local-port", type=int, default=5556, help="use 0 for an ephemeral source port")
    parser.add_argument("--dst", type=parse_mac, default=parse_mac("ff:ff:ff:ff:ff:ff"))
    parser.add_argument("--src", type=parse_mac, default=parse_mac("02:4d:53:52:58:01"))
    parser.add_argument("--ethertype", type=lambda value: int(value, 0), default=0x88B6)
    parser.add_argument("--payload", help="ASCII payload bytes to send")
    parser.add_argument("request_line", nargs="?", help="Moonshot HTTP request line payload")
    args = parser.parse_args()

    if not 0 <= args.ethertype <= 0xFFFF:
        raise SystemExit("ethertype must fit in 16 bits")

    payload_text = args.payload if args.payload is not None else args.request_line
    if payload_text is None:
        payload_text = DEFAULT_HTTP_LINE

    payload = payload_text.encode("ascii")
    frame = args.dst + args.src + args.ethertype.to_bytes(2, "big") + payload
    if len(frame) < 60:
        frame += bytes(60 - len(frame))

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((args.local_host, args.local_port))
        sock.sendto(frame, (args.qemu_host, args.qemu_port))

    dst = ":".join(f"{byte:02x}" for byte in args.dst)
    src = ":".join(f"{byte:02x}" for byte in args.src)
    print(
        f"sent {len(frame)} byte Ethernet frame to {args.qemu_host}:{args.qemu_port} "
        f"dst={dst} src={src} ethertype=0x{args.ethertype:04x} payload={payload_text!r}"
    )


if __name__ == "__main__":
    main()
