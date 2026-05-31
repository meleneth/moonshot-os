#!/usr/bin/env bash
set -u

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${MOONSHOT_NET_HTTP_DIR:-$ROOT_DIR/build/net-http}"
ISO="${MOONSHOT_ISO:-$ROOT_DIR/build/moonshot.iso}"
HOST_HTTP_PORT="${HOST_HTTP_PORT:-8080}"
GUEST_HTTP_ADDR="${GUEST_HTTP_ADDR:-10.0.2.15}"
GUEST_HTTP_PORT="${GUEST_HTTP_PORT:-80}"
GUEST_NETMASK="${GUEST_NETMASK:-255.255.255.0}"
GUEST_GATEWAY="${GUEST_GATEWAY:-10.0.2.2}"
CURL_TIMEOUT="${CURL_TIMEOUT:-8}"
CURL_CONNECT_TIMEOUT="${CURL_CONNECT_TIMEOUT:-2}"
QEMU_BIN="${QEMU_BIN:-qemu-system-x86_64}"
QEMU_NETDEV_ARG="user,id=net0,hostfwd=tcp::$HOST_HTTP_PORT-$GUEST_HTTP_ADDR:$GUEST_HTTP_PORT"
PID_FILE="$BUILD_DIR/qemu.pid"
SERIAL_LOG="$BUILD_DIR/serial.log"
QEMU_LOG="$BUILD_DIR/qemu.log"
QEMU_STDOUT_LOG="$BUILD_DIR/qemu.stdout.log"
QEMU_STDERR_LOG="$BUILD_DIR/qemu.stderr.log"

usage() {
    cat <<EOF
usage: $0 {start|smoke|stop|diagnose}

Environment:
  HOST_HTTP_PORT=$HOST_HTTP_PORT
  GUEST_HTTP_ADDR=$GUEST_HTTP_ADDR
  GUEST_HTTP_PORT=$GUEST_HTTP_PORT
  GUEST_NETMASK=$GUEST_NETMASK
  GUEST_GATEWAY=$GUEST_GATEWAY
  CURL_TIMEOUT=$CURL_TIMEOUT
  CURL_CONNECT_TIMEOUT=$CURL_CONNECT_TIMEOUT
  MOONSHOT_NET_HTTP_DIR=$BUILD_DIR
EOF
}

is_pid_running() {
    local pid="$1"
    [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null
}

pid_from_file() {
    [[ -f "$PID_FILE" ]] && sed -n '1p' "$PID_FILE"
}

port_listener_info() {
    local port="$1"
    if command -v ss >/dev/null 2>&1; then
        ss -ltnp 2>/dev/null | awk -v port=":$port" 'NR == 1 || index($0, port) != 0'
        return
    fi
    if command -v lsof >/dev/null 2>&1; then
        lsof -nP -iTCP:"$port" -sTCP:LISTEN 2>/dev/null
        return
    fi
    echo "Neither ss nor lsof is available for listener diagnostics."
}

port_is_listening() {
    local port="$1"
    if command -v ss >/dev/null 2>&1; then
        ss -ltn 2>/dev/null | awk -v port=":$port" 'NR > 1 && index($0, port) != 0 { found = 1 } END { exit found ? 0 : 1 }'
        return
    fi
    if command -v lsof >/dev/null 2>&1; then
        lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1
        return
    fi
    return 1
}

matching_qemu_pids() {
    pgrep -f "qemu-system-x86_64.*moonshot.iso.*hostfwd=tcp::.*-.*:80" 2>/dev/null || true
}

stop_pid() {
    local pid="$1"
    local label="$2"
    if ! is_pid_running "$pid"; then
        return 0
    fi

    echo "Stopping $label QEMU pid $pid"
    kill "$pid" 2>/dev/null || true
    for _ in {1..20}; do
        if ! is_pid_running "$pid"; then
            return 0
        fi
        sleep 0.1
    done
    echo "QEMU pid $pid did not exit after SIGTERM; sending SIGKILL"
    kill -9 "$pid" 2>/dev/null || true
}

stop_all() {
    mkdir -p "$BUILD_DIR"
    local pid
    pid="$(pid_from_file || true)"
    if [[ -n "${pid:-}" ]]; then
        stop_pid "$pid" "recorded net-http"
    fi

    local matched
    matched="$(matching_qemu_pids)"
    if [[ -n "$matched" ]]; then
        while read -r pid; do
            [[ -n "$pid" ]] && stop_pid "$pid" "matching moonshot hostfwd"
        done <<< "$matched"
    fi

    rm -f "$PID_FILE"
}

diagnose_log_markers() {
    if [[ ! -f "$SERIAL_LOG" ]]; then
        echo "serial log: not present at $SERIAL_LOG"
        return
    fi

    echo "serial log: $SERIAL_LOG"
    for marker in \
        "virtio-net readiness: device-discovered" \
        "virtio-net readiness: rx-queue-initialized" \
        "virtio-net readiness: rx-buffers-posted" \
        "virtio-net readiness: dhcp-disabled-static-ip" \
        "virtio-net readiness: ipv4-configured" \
        "virtio-net readiness: arp-ready" \
        "virtio-net readiness: static-ip-announced" \
        "virtio-net TCP SYN received" \
        "virtio-net TCP endpoint accepted connection" \
        "virtio-net TCP accept failed" \
        "EventPort delivered HTTP request event" \
        "HTTP network response TCP send" \
        "virtio-net TCP HTTP response bridge"; do
        if grep -q "$marker" "$SERIAL_LOG"; then
            echo "  ok: $marker"
        else
            echo "  missing: $marker"
        fi
    done

    if grep -q "virtio-net RX counters completions 0x0" "$SERIAL_LOG" || ! grep -q "virtio-net poll_rx isr_status" "$SERIAL_LOG"; then
        echo "  note: no obvious virtio RX interrupt/completion activity in current log"
    fi
}

diagnose() {
    mkdir -p "$BUILD_DIR"
    echo "Moonshot net-http diagnostics"
    echo "HOST_HTTP_PORT=$HOST_HTTP_PORT"
    echo "guest IPv4 address: $GUEST_HTTP_ADDR"
    echo "guest netmask: $GUEST_NETMASK"
    echo "guest gateway/router: $GUEST_GATEWAY"
    echo "hostfwd target: $GUEST_HTTP_ADDR:$GUEST_HTTP_PORT"
    echo "QEMU -netdev: $QEMU_NETDEV_ARG"
    echo "curl command: curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT http://127.0.0.1:$HOST_HTTP_PORT/"
    echo

    local pid
    pid="$(pid_from_file || true)"
    if [[ -n "${pid:-}" ]] && is_pid_running "$pid"; then
        echo "recorded QEMU: running pid $pid"
    elif [[ -n "${pid:-}" ]]; then
        echo "recorded QEMU: pid $pid is not running"
    else
        echo "recorded QEMU: no pid file"
    fi

    local matched
    matched="$(matching_qemu_pids)"
    if [[ -n "$matched" ]]; then
        echo "matching QEMU processes:"
        while read -r pid; do
            [[ -n "$pid" ]] && ps -p "$pid" -o pid=,stat=,args=
        done <<< "$matched"
    else
        echo "matching QEMU processes: none"
    fi

    echo
    echo "host port listeners:"
    port_listener_info "$HOST_HTTP_PORT"
    echo
    diagnose_log_markers

    if [[ -f "$SERIAL_LOG" ]]; then
        echo
        echo "last 160 serial log lines:"
        tail -n 160 "$SERIAL_LOG"
    fi
    if [[ -s "$QEMU_STDERR_LOG" ]]; then
        echo
        echo "last 80 QEMU stderr lines:"
        tail -n 80 "$QEMU_STDERR_LOG"
    fi
    if [[ -s "$QEMU_STDOUT_LOG" ]]; then
        echo
        echo "last 80 QEMU stdout lines:"
        tail -n 80 "$QEMU_STDOUT_LOG"
    fi
    if [[ -s "$QEMU_LOG" ]]; then
        echo
        echo "last 80 QEMU debug log lines:"
        tail -n 80 "$QEMU_LOG"
    fi
}

start() {
    mkdir -p "$BUILD_DIR"
    if [[ ! -f "$ISO" ]]; then
        echo "Missing ISO: $ISO"
        echo "Run make first."
        exit 1
    fi

    stop_all
    if port_is_listening "$HOST_HTTP_PORT"; then
        echo "Host port $HOST_HTTP_PORT is already listening; refusing to start QEMU."
        port_listener_info "$HOST_HTTP_PORT"
        exit 1
    fi

    : > "$SERIAL_LOG"
    : > "$QEMU_STDOUT_LOG"
    : > "$QEMU_STDERR_LOG"
    echo "Starting Moonshot QEMU HTTP hostfwd on 127.0.0.1:$HOST_HTTP_PORT -> guest $GUEST_HTTP_ADDR:$GUEST_HTTP_PORT"
    echo "Guest IPv4: $GUEST_HTTP_ADDR netmask $GUEST_NETMASK gateway/router $GUEST_GATEWAY"
    echo "QEMU -netdev: $QEMU_NETDEV_ARG"
    echo "Serial log: $SERIAL_LOG"
    echo "QEMU debug log: $QEMU_LOG"
    echo "curl command: curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT http://127.0.0.1:$HOST_HTTP_PORT/"

    local qemu_args=(
        -M q35 \
        -cdrom "$ISO" \
        -netdev "$QEMU_NETDEV_ARG" \
        -device virtio-net-pci,netdev=net0,disable-modern=on \
        -display none \
        -serial "file:$SERIAL_LOG" \
        -no-reboot \
        -no-shutdown \
        -d int \
        -d cpu_reset \
        -d guest_errors \
        -D "$QEMU_LOG" \
        -m 512M
    )

    if [[ "${NET_HTTP_DETACH:-0}" == "1" ]]; then
        nohup "$QEMU_BIN" "${qemu_args[@]}" >"$QEMU_STDOUT_LOG" 2>"$QEMU_STDERR_LOG" &
    else
        "$QEMU_BIN" "${qemu_args[@]}" >"$QEMU_STDOUT_LOG" 2>"$QEMU_STDERR_LOG" &
    fi

    local qemu_pid=$!
    echo "$qemu_pid" > "$PID_FILE"
    echo "QEMU pid: $qemu_pid"
    sleep 0.5
    if ! is_pid_running "$qemu_pid"; then
        echo "QEMU exited immediately; startup failed."
        rm -f "$PID_FILE"
        diagnose
        exit 1
    fi

    if [[ "${NET_HTTP_DETACH:-0}" == "1" ]]; then
        return
    fi

    trap 'stop_all; exit 130' INT TERM
    tail -n +1 -f "$SERIAL_LOG" &
    local tail_pid=$!
    wait "$qemu_pid"
    local status=$?
    kill "$tail_pid" 2>/dev/null || true
    wait "$tail_pid" 2>/dev/null || true
    rm -f "$PID_FILE"
    echo "QEMU exited with status $status"
    exit "$status"
}

smoke() {
    mkdir -p "$BUILD_DIR"
    local url="http://127.0.0.1:$HOST_HTTP_PORT/"
    echo "Running bounded HTTP smoke probe:"
    echo "curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT $url"

    if ! command -v curl >/dev/null 2>&1; then
        echo "curl is not available."
        diagnose
        exit 1
    fi

    local output="$BUILD_DIR/curl.out"
    curl -v --fail --max-time "$CURL_TIMEOUT" --connect-timeout "$CURL_CONNECT_TIMEOUT" "$url" >"$output" 2>&1
    local status=$?
    if [[ "$status" -eq 0 ]]; then
        cat "$output"
        echo "PASS net-http smoke probe"
        return
    fi

    echo "FAIL net-http smoke probe; curl exited $status"
    cat "$output"
    echo
    diagnose
    exit "$status"
}

cmd="${1:-}"
case "$cmd" in
    start) start ;;
    smoke) smoke ;;
    stop) stop_all ;;
    diagnose) diagnose ;;
    *) usage; exit 2 ;;
esac
