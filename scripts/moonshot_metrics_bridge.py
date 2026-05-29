#!/usr/bin/env python3
import argparse
import socket
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

METRICS_ETHERTYPE = 0x88B7
METRICS_REQUEST_ETHERTYPE = 0x88B8
METRICS_MAGIC = 0x544D534D
METRICS_VERSION = 1
MIN_ETHERNET_FRAME = 60

METRIC_NAMES = {
    1: "moonshot_virtio_rx_frames_total",
    2: "moonshot_virtio_tx_frames_total",
    3: "moonshot_custom_ethertype_frames_total",
    4: "moonshot_http_ingress_accepted_total",
    5: "moonshot_http_parse_failed_total",
    6: "moonshot_invocations_accepted_total",
    7: "moonshot_responses_finished_total",
    8: "moonshot_lifecycle_rejects_total",
    9: "moonshot_writev_calls_total",
    10: "moonshot_request_storage_rejects_total",
    11: "moonshot_invocations_suspended_total",
    12: "moonshot_invocations_resumed_total",
    13: "moonshot_delay_requests_total",
    14: "moonshot_event_wait_total",
    15: "moonshot_events_delivered_total",
    16: "moonshot_http_events_delivered_total",
    17: "moonshot_event_lifecycle_rejects_total",
}


class MetricsState:
    def __init__(self):
        self._lock = threading.Lock()
        self._values = {metric_id: 0 for metric_id in METRIC_NAMES}
        self._last_update = 0.0

    def update(self, entries):
        with self._lock:
            for metric_id, value in entries.items():
                if metric_id in METRIC_NAMES:
                    self._values[metric_id] = value
            self._last_update = time.time()

    def render_prometheus(self):
        with self._lock:
            values = dict(self._values)
            last_update = self._last_update

        lines = []
        for metric_id, name in METRIC_NAMES.items():
            lines.append(f"# TYPE {name} counter")
            lines.append(f"{name} {values[metric_id]}")
        lines.append("# TYPE moonshot_metrics_bridge_last_update_seconds gauge")
        lines.append(f"moonshot_metrics_bridge_last_update_seconds {last_update:.6f}")
        return "\n".join(lines) + "\n"


def mac_bytes(text):
    parts = text.split(":")
    if len(parts) != 6:
        raise argparse.ArgumentTypeError("MAC must have six colon-separated bytes")
    try:
        return bytes(int(part, 16) for part in parts)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("MAC bytes must be hexadecimal") from exc


def ethernet_frame(dst, src, ethertype, payload=b""):
    frame = dst + src + ethertype.to_bytes(2, "big") + payload
    if len(frame) < MIN_ETHERNET_FRAME:
        frame += bytes(MIN_ETHERNET_FRAME - len(frame))
    return frame


def parse_metrics_frame(frame):
    if len(frame) < 14 or int.from_bytes(frame[12:14], "big") != METRICS_ETHERTYPE:
        return None

    payload = frame[14:]
    if len(payload) < 8:
        return None

    magic, version, count = struct.unpack_from("<IHH", payload, 0)
    if magic != METRICS_MAGIC or version != METRICS_VERSION:
        return None

    offset = 8
    entries = {}
    for _ in range(count):
        if offset + 12 > len(payload):
            break
        metric_id, _reserved, value = struct.unpack_from("<HHQ", payload, offset)
        entries[metric_id] = value
        offset += 12
    return entries


class MetricsHandler(BaseHTTPRequestHandler):
    state = None

    def do_GET(self):
        if self.path != "/metrics":
            self.send_error(404)
            return

        body = self.state.render_prometheus().encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, _format, *_args):
        return


def udp_loop(sock, state, stop_event):
    sock.settimeout(0.25)
    while not stop_event.is_set():
        try:
            frame, _addr = sock.recvfrom(4096)
        except socket.timeout:
            continue

        entries = parse_metrics_frame(frame)
        if entries is not None:
            state.update(entries)


def request_loop(sock, qemu_addr, request_frame, interval, stop_event):
    if interval <= 0:
        return

    while not stop_event.is_set():
        sock.sendto(request_frame, qemu_addr)
        stop_event.wait(interval)


def inject_loop(inject_sock, qemu_sock, qemu_addr, stop_event):
    inject_sock.settimeout(0.25)
    while not stop_event.is_set():
        try:
            frame, _addr = inject_sock.recvfrom(4096)
        except socket.timeout:
            continue
        qemu_sock.sendto(frame, qemu_addr)


def main():
    parser = argparse.ArgumentParser(description="Bridge Moonshot custom metrics frames to Prometheus text format.")
    parser.add_argument("--qemu-host", default="127.0.0.1")
    parser.add_argument("--qemu-port", type=int, default=5555)
    parser.add_argument("--local-host", default="127.0.0.1")
    parser.add_argument("--local-port", type=int, default=5556)
    parser.add_argument("--http-host", default="0.0.0.0")
    parser.add_argument("--http-port", type=int, default=9109)
    parser.add_argument("--inject-port", type=int, default=5557, help="UDP port for frames the bridge should forward to QEMU")
    parser.add_argument("--request-interval", type=float, default=1.0)
    parser.add_argument("--dst", type=mac_bytes, default=mac_bytes("ff:ff:ff:ff:ff:ff"))
    parser.add_argument("--src", type=mac_bytes, default=mac_bytes("02:4d:53:4d:54:01"))
    args = parser.parse_args()

    state = MetricsState()
    stop_event = threading.Event()
    qemu_addr = (args.qemu_host, args.qemu_port)
    request_frame = ethernet_frame(args.dst, args.src, METRICS_REQUEST_ETHERTYPE)

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as qemu_sock:
        qemu_sock.bind((args.local_host, args.local_port))

        threads = [
            threading.Thread(target=udp_loop, args=(qemu_sock, state, stop_event), daemon=True),
            threading.Thread(target=request_loop, args=(qemu_sock, qemu_addr, request_frame, args.request_interval, stop_event), daemon=True),
        ]

        inject_sock = None
        if args.inject_port > 0:
            inject_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            inject_sock.bind((args.local_host, args.inject_port))
            threads.append(threading.Thread(target=inject_loop, args=(inject_sock, qemu_sock, qemu_addr, stop_event), daemon=True))

        MetricsHandler.state = state
        httpd = ThreadingHTTPServer((args.http_host, args.http_port), MetricsHandler)
        threads.append(threading.Thread(target=httpd.serve_forever, daemon=True))

        for thread in threads:
            thread.start()

        print(
            f"moonshot metrics bridge: qemu {args.local_host}:{args.local_port} -> {args.qemu_host}:{args.qemu_port}, "
            f"http http://{args.http_host}:{args.http_port}/metrics"
        )
        if args.inject_port > 0:
            print(f"moonshot metrics bridge: forwarding inject UDP {args.local_host}:{args.inject_port} -> QEMU")

        try:
            while True:
                time.sleep(3600)
        except KeyboardInterrupt:
            stop_event.set()
            httpd.shutdown()
        finally:
            if inject_sock is not None:
                inject_sock.close()


if __name__ == "__main__":
    main()
