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
CURL_SHORT_TIMEOUT="${CURL_SHORT_TIMEOUT:-5}"
CURL_SHORT_CONNECT_TIMEOUT="${CURL_SHORT_CONNECT_TIMEOUT:-1}"
SMOKE_LISTENER_WAIT="${SMOKE_LISTENER_WAIT:-5}"
CURL_REPEAT_COUNT="${CURL_REPEAT_COUNT:-20}"
QEMU_BIN="${QEMU_BIN:-qemu-system-x86_64}"
QEMU_ACCEL="${QEMU_ACCEL:-}"
QEMU_STARTUP_GRACE="${QEMU_STARTUP_GRACE:-2}"
QEMU_NETDEV_ARG="user,id=net0,hostfwd=tcp::$HOST_HTTP_PORT-$GUEST_HTTP_ADDR:$GUEST_HTTP_PORT"
PID_FILE="$BUILD_DIR/qemu.pid"
SERIAL_LOG="$BUILD_DIR/serial.log"
QEMU_LOG="$BUILD_DIR/qemu.log"
QEMU_STDOUT_LOG="$BUILD_DIR/qemu.stdout.log"
QEMU_STDERR_LOG="$BUILD_DIR/qemu.stderr.log"
QEMU_CMD_LOG="$BUILD_DIR/qemu.cmd"
QEMU_EXIT_LOG="$BUILD_DIR/qemu.exit"
QEMU_EXIT_REASON_LOG="$BUILD_DIR/qemu.exit.reason"
QEMU_LIFECYCLE_LOG="$BUILD_DIR/qemu.lifecycle.log"
SUPERVISOR_PID_FILE="$BUILD_DIR/qemu-supervisor.pid"
SUPERVISOR_STDOUT_LOG="$BUILD_DIR/qemu-supervisor.stdout.log"
SUPERVISOR_STDERR_LOG="$BUILD_DIR/qemu-supervisor.stderr.log"
SUPERVISOR_HEARTBEAT_LOG="$BUILD_DIR/qemu-supervisor.heartbeat"
SMOKE_REPORT_LOG="$BUILD_DIR/smoke.report.log"
HARNESS_KILL_LOG="$BUILD_DIR/harness.kill.log"

usage() {
    cat <<EOF
usage: $0 {start|smoke|repeat-smoke|repeat-smoke-close|repeat-smoke-short-timeout|stop|diagnose}

Environment:
  HOST_HTTP_PORT=$HOST_HTTP_PORT
  GUEST_HTTP_ADDR=$GUEST_HTTP_ADDR
  GUEST_HTTP_PORT=$GUEST_HTTP_PORT
  GUEST_NETMASK=$GUEST_NETMASK
  GUEST_GATEWAY=$GUEST_GATEWAY
  CURL_TIMEOUT=$CURL_TIMEOUT
  CURL_CONNECT_TIMEOUT=$CURL_CONNECT_TIMEOUT
  CURL_SHORT_TIMEOUT=$CURL_SHORT_TIMEOUT
  CURL_SHORT_CONNECT_TIMEOUT=$CURL_SHORT_CONNECT_TIMEOUT
  SMOKE_LISTENER_WAIT=$SMOKE_LISTENER_WAIT
  CURL_REPEAT_COUNT=$CURL_REPEAT_COUNT
  QEMU_ACCEL=$QEMU_ACCEL
  QEMU_STARTUP_GRACE=$QEMU_STARTUP_GRACE
  MOONSHOT_NET_HTTP_DIR=$BUILD_DIR
EOF
}

now_utc() {
    date -u '+%Y-%m-%dT%H:%M:%SZ'
}

lifecycle_note() {
    mkdir -p "$BUILD_DIR"
    echo "$(now_utc) $*" >> "$QEMU_LIFECYCLE_LOG"
}

build_qemu_args() {
    QEMU_ARGS=(
        -M q35
        -cdrom "$ISO"
        -netdev "$QEMU_NETDEV_ARG"
        -device virtio-net-pci,netdev=net0,disable-modern=on
        -display none
        -serial "file:$SERIAL_LOG"
        -no-reboot
        -no-shutdown
        -d int
        -d cpu_reset
        -d guest_errors
        -D "$QEMU_LOG"
        -m 512M
    )
    if [[ -n "$QEMU_ACCEL" ]]; then
        QEMU_ARGS+=(-accel "$QEMU_ACCEL")
    fi
}

qemu_exit_reason() {
    local status="$1"
    if [[ "$status" -eq 0 ]]; then
        echo "exited cleanly with status 0"
    elif [[ "$status" -ge 128 ]]; then
        echo "terminated by signal $((status - 128)) (wait status $status)"
    else
        echo "exited with non-zero status $status"
    fi
}

format_command() {
    printf '%q' "$1"
    shift
    local arg
    for arg in "$@"; do
        printf ' %q' "$arg"
    done
    printf '\n'
}

write_qemu_command_log() {
    build_qemu_args
    {
        echo "QEMU command:"
        format_command "$QEMU_BIN" "${QEMU_ARGS[@]}"
        echo
        echo "QEMU_BIN=$QEMU_BIN"
        echo "QEMU_ACCEL=${QEMU_ACCEL:-default}"
        echo "effective uid=$(id -u 2>/dev/null || echo unknown)"
        echo "detach=${NET_HTTP_DETACH:-0}"
        echo "daemonize=no"
        echo "backgrounding=${NET_HTTP_DETACH:-0}"
    } > "$QEMU_CMD_LOG"
}

print_qemu_command() {
    if [[ -f "$QEMU_CMD_LOG" ]]; then
        cat "$QEMU_CMD_LOG"
        return
    fi
    build_qemu_args
    echo "QEMU command:"
    format_command "$QEMU_BIN" "${QEMU_ARGS[@]}"
    echo "QEMU_ACCEL=${QEMU_ACCEL:-default}"
}

print_tail_if_present() {
    local label="$1"
    local path="$2"
    local lines="$3"
    echo
    echo "$label: $path"
    if [[ -s "$path" ]]; then
        echo "last $lines lines:"
        tail -n "$lines" "$path"
    elif [[ -f "$path" ]]; then
        echo "present but empty"
    else
        echo "not present"
    fi
}

is_pid_running() {
    local pid="$1"
    [[ -n "$pid" ]] && ps -p "$pid" >/dev/null 2>&1
}

is_pid_zombie() {
    local pid="$1"
    [[ -n "$pid" ]] && [[ "$(ps -o stat= -p "$pid" 2>/dev/null | awk '{print $1}')" == Z* ]]
}

process_state() {
    local pid="$1"
    if [[ -z "$pid" ]]; then
        echo "unknown_no_pid"
    elif is_pid_zombie "$pid"; then
        echo "not_running"
    elif is_pid_running "$pid"; then
        echo "running"
    elif [[ -d "/proc/$pid" ]]; then
        echo "running"
    else
        echo "unknown_unobservable"
    fi
}

qemu_process_state() {
    local pid="$1"
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        echo "exited_captured"
        return
    fi
    process_state "$pid"
}

qemu_pid_visibility() {
    local pid="$1"
    if [[ -z "$pid" ]]; then
        echo "no_pid"
    elif is_pid_running "$pid" || [[ -d "/proc/$pid" ]]; then
        echo "visible"
    else
        echo "unobservable"
    fi
}

qemu_state_source() {
    local pid="$1"
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        echo "supervisor_exit"
    elif [[ -n "$(qemu_stderr_signal_line)" ]]; then
        echo "qemu_stderr"
    elif [[ -z "$pid" ]]; then
        echo "pidfile"
    elif is_pid_running "$pid" || [[ -d "/proc/$pid" ]]; then
        echo "ps"
    else
        echo "unknown"
    fi
}

qemu_exit_confidence() {
    local pid="$1"
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        echo "high"
    elif harness_kill_recorded_for_pid "$pid"; then
        echo "high"
    elif [[ -n "$(qemu_stderr_signal_line)" ]]; then
        echo "high"
    elif [[ -z "$pid" ]]; then
        echo "none"
    elif [[ "$(qemu_process_state "$pid")" == "not_running" ]]; then
        echo "medium"
    else
        echo "none"
    fi
}

qemu_exit_evidence_present() {
    local pid="$1"
    [[ -f "$QEMU_EXIT_LOG" ]] ||
        [[ -n "$(qemu_stderr_signal_line)" ]] ||
        harness_kill_recorded_for_pid "$pid" ||
        [[ "$(qemu_process_state "$pid")" == "not_running" ]]
}

qemu_definitely_exited() {
    local pid="$1"
    local state
    state="$(qemu_process_state "$pid")"
    [[ "$state" == "exited_captured" || "$state" == "not_running" ]]
}

process_command_line() {
    local pid="$1"
    if [[ -z "$pid" ]]; then
        echo ""
        return
    fi
    ps -p "$pid" -o args= 2>/dev/null || true
}

process_identity_line() {
    local pid="$1"
    if [[ -z "$pid" ]]; then
        echo "pid=none"
        return
    fi
    ps -p "$pid" -o pid=,ppid=,pgid=,sid=,stat=,args= 2>/dev/null || echo "pid=$pid not present"
}

is_qemu_process() {
    local pid="$1"
    local command
    command="$(process_command_line "$pid")"
    [[ "$command" == *"qemu-system-"* && "$command" == *"moonshot.iso"* ]]
}

is_supervisor_process() {
    local pid="$1"
    local command
    command="$(process_command_line "$pid")"
    [[ "$command" == *"net-http.sh supervise"* || "$command" == *"scripts/net-http.sh supervise"* ]]
}

log_harness_kill_intent() {
    local signal="$1"
    local pid="$2"
    local label="$3"
    local caller="$4"
    mkdir -p "$BUILD_DIR"
    {
        echo "$(now_utc) signal=$signal target_pid=$pid label=$label caller=$caller bash_pid=$$ parent_pid=$PPID"
        echo "target: $(process_identity_line "$pid")"
        echo "self: $(process_identity_line "$$")"
        echo "parent: $(process_identity_line "$PPID")"
    } >> "$HARNESS_KILL_LOG"
    lifecycle_note "kill intent signal=$signal target_pid=$pid label=$label caller=$caller bash_pid=$$ parent_pid=$PPID"
    echo "Harness kill intent: signal=$signal target_pid=$pid label=$label caller=$caller bash_pid=$$ parent_pid=$PPID"
    echo "Target process: $(process_identity_line "$pid")"
}

send_logged_signal() {
    local signal="$1"
    local pid="$2"
    local label="$3"
    local caller="$4"
    log_harness_kill_intent "$signal" "$pid" "$label" "$caller"
    kill "-$signal" "$pid" 2>/dev/null || true
}

qemu_stderr_signal_line() {
    if [[ ! -s "$QEMU_STDERR_LOG" ]]; then
        return
    fi
    grep -E "terminating on signal|signal [0-9]+ from pid" "$QEMU_STDERR_LOG" | tail -n 1 || true
}

qemu_stderr_killer_pid() {
    local line
    line="$(qemu_stderr_signal_line)"
    if [[ "$line" =~ from[[:space:]]pid[[:space:]]([0-9]+) ]]; then
        echo "${BASH_REMATCH[1]}"
    fi
}

harness_kill_recorded_for_pid() {
    local pid="$1"
    [[ -n "$pid" ]] && [[ -f "$HARNESS_KILL_LOG" ]] && grep -q "target_pid=$pid" "$HARNESS_KILL_LOG"
}

classify_pre_curl_qemu_exit() {
    local pid="$1"
    local signal_line
    signal_line="$(qemu_stderr_signal_line)"
    local killer_pid
    killer_pid="$(qemu_stderr_killer_pid)"
    local state
    state="$(qemu_process_state "$pid")"

    if harness_kill_recorded_for_pid "$pid"; then
        echo "  1b. QEMU was terminated by harness/bash before curl"
        echo "  harness kill log contains target_pid=$pid"
        return
    fi
    if [[ -n "$signal_line" && "$signal_line" == *"signal 15"* && "$signal_line" == *"bash"* ]]; then
        echo "  1b. QEMU was terminated by harness/bash before curl"
        echo "  qemu stderr: $signal_line"
        if [[ -n "$killer_pid" ]]; then
            echo "  killer pid from stderr: $killer_pid"
            echo "  killer process now: $(process_identity_line "$killer_pid")"
        fi
        return
    fi
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        if [[ -f "$QEMU_EXIT_REASON_LOG" ]] && grep -q "intentional_harness_kill=yes" "$QEMU_EXIT_REASON_LOG"; then
            echo "  1b. QEMU was terminated by harness/bash before curl"
        else
            echo "  1a. QEMU exited/crashed on its own before curl"
        fi
        echo "  QEMU exit code: $(cat "$QEMU_EXIT_LOG")"
        if [[ -n "$signal_line" ]]; then
            echo "  qemu stderr: $signal_line"
        fi
        return
    fi
    if [[ "$state" == "unknown_unobservable" ]]; then
        echo "  QEMU PID visibility unknown due to permissions; not classifying as exited"
        return
    fi
    if [[ "$state" == "unknown_no_pid" ]]; then
        echo "  QEMU PID unavailable; no exit classification without supervisor/stderr evidence"
        return
    fi
    echo "  1c. QEMU exit reason unknown before curl"
    if [[ -n "$signal_line" ]]; then
        echo "  qemu stderr: $signal_line"
    fi
}

pid_from_file() {
    [[ -f "$PID_FILE" ]] && sed -n '1p' "$PID_FILE"
}

supervisor_pid_from_file() {
    [[ -f "$SUPERVISOR_PID_FILE" ]] && sed -n '1p' "$SUPERVISOR_PID_FILE"
}

write_exit_status() {
    local status="$1"
    local pid="${2:-}"
    local reason
    reason="$(qemu_exit_reason "$status")"
    echo "$status" > "$QEMU_EXIT_LOG"
    {
        echo "timestamp=$(now_utc)"
        echo "$reason"
        if [[ -n "$pid" ]]; then
            if [[ -f "$HARNESS_KILL_LOG" ]] && grep -q "target_pid=$pid" "$HARNESS_KILL_LOG"; then
                echo "intentional_harness_kill=yes"
            else
                echo "intentional_harness_kill=no"
            fi
        fi
        if [[ -s "$QEMU_STDERR_LOG" ]]; then
            grep -E "terminating on signal|signal [0-9]+ from pid" "$QEMU_STDERR_LOG" | tail -n 3 || true
        fi
    } > "$QEMU_EXIT_REASON_LOG"
    lifecycle_note "qemu exit status=$status pid=${pid:-unknown} reason=$reason"
}

supervisor_signal_exit() {
    local signal="$1"
    lifecycle_note "supervisor received signal=$signal pid=$$ qemu_pid=${SUPERVISED_QEMU_PID:-unknown}"
    exit "$((128 + signal))"
}

record_preflight_failure() {
    local reason="$1"
    echo "preflight failed: $reason" > "$QEMU_EXIT_REASON_LOG"
    lifecycle_note "preflight failed: $reason"
}

print_boot_artifact_info() {
    echo "ISO path: $ISO"
    if [[ -e "$ISO" ]]; then
        ls -lh "$ISO" 2>/dev/null || true
        if command -v file >/dev/null 2>&1; then
            file "$ISO" 2>/dev/null || true
        else
            echo "file command: unavailable"
        fi
    else
        echo "ISO path status: missing"
    fi
}

preflight() {
    mkdir -p "$BUILD_DIR"
    if ! command -v "$QEMU_BIN" >/dev/null 2>&1; then
        record_preflight_failure "QEMU binary not found: $QEMU_BIN"
        echo "QEMU binary not found: $QEMU_BIN"
        return 1
    fi
    if [[ ! -f "$ISO" ]]; then
        record_preflight_failure "ISO missing: $ISO"
        echo "Missing ISO: $ISO"
        echo "Run make first."
        return 1
    fi
    if [[ ! -s "$ISO" ]]; then
        record_preflight_failure "ISO exists but has zero size: $ISO"
        echo "ISO exists but has zero size: $ISO"
        return 1
    fi
    return 0
}

port_listener_info() {
    local port="$1"
    if command -v ss >/dev/null 2>&1; then
        echo "ss -ltnp:"
        ss -ltnp 2>/dev/null | awk -v port=":$port" 'NR == 1 || index($0, port) != 0'
    else
        echo "ss -ltnp: unavailable"
    fi
    if command -v lsof >/dev/null 2>&1; then
        echo "lsof fallback:"
        lsof -nP -iTCP:"$port" -sTCP:LISTEN 2>/dev/null
        return
    fi
    echo "lsof fallback: unavailable"
}

host_socket_state() {
    local port="$1"
    if command -v ss >/dev/null 2>&1; then
        echo "ss -tanp:"
        ss -tanp 2>/dev/null | awk -v port=":$port" 'NR == 1 || index($0, port) != 0'
    else
        echo "ss -tanp: unavailable"
    fi
    if command -v lsof >/dev/null 2>&1; then
        echo "lsof all TCP for port:"
        lsof -nP -iTCP:"$port" 2>/dev/null || true
    else
        echo "lsof all TCP for port: unavailable"
    fi
    if command -v netstat >/dev/null 2>&1; then
        echo "netstat -tanp:"
        netstat -tanp 2>/dev/null | awk -v port=":$port" 'NR <= 2 || index($0, port) != 0'
    else
        echo "netstat -tanp: unavailable"
    fi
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
    local expected="${3:-qemu}"
    local caller="${FUNCNAME[1]:-main}"
    if [[ "$(process_state "$pid")" != "running" ]]; then
        return 0
    fi

    if [[ "$expected" == "qemu" ]] && ! is_qemu_process "$pid"; then
        lifecycle_note "skip stop label=$label pid=$pid reason=not-qemu caller=$caller command=$(process_command_line "$pid")"
        echo "Skipping stop for $label pid $pid: target is not the recorded QEMU command."
        echo "Target process: $(process_identity_line "$pid")"
        return 0
    fi
    if [[ "$expected" == "supervisor" ]] && ! is_supervisor_process "$pid"; then
        lifecycle_note "skip stop label=$label pid=$pid reason=not-supervisor caller=$caller command=$(process_command_line "$pid")"
        echo "Skipping stop for $label pid $pid: target is not the net-http supervisor."
        echo "Target process: $(process_identity_line "$pid")"
        return 0
    fi

    echo "Stopping $label QEMU pid $pid"
    send_logged_signal TERM "$pid" "$label" "$caller"
    for _ in {1..20}; do
        if [[ "$(process_state "$pid")" != "running" ]]; then
            return 0
        fi
        sleep 0.1
    done
    echo "QEMU pid $pid did not exit after SIGTERM; sending SIGKILL"
    send_logged_signal KILL "$pid" "$label" "$caller"
}

stop_all() {
    mkdir -p "$BUILD_DIR"
    local pid
    pid="$(pid_from_file || true)"
    if [[ -n "${pid:-}" ]]; then
        stop_pid "$pid" "recorded net-http" qemu
    fi

    pid="$(supervisor_pid_from_file || true)"
    if [[ -n "${pid:-}" ]]; then
        stop_pid "$pid" "recorded net-http supervisor" supervisor
    fi

    local matched
    matched="$(matching_qemu_pids)"
    if [[ -n "$matched" ]]; then
        while read -r pid; do
            [[ -n "$pid" ]] && [[ "$pid" != "$$" ]] && stop_pid "$pid" "matching moonshot hostfwd" qemu
        done <<< "$matched"
    fi

    rm -f "$PID_FILE"
    rm -f "$SUPERVISOR_PID_FILE"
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

serial_marker_count() {
    local marker="$1"
    if [[ ! -f "$SERIAL_LOG" ]]; then
        echo 0
        return
    fi
    grep -c "$marker" "$SERIAL_LOG" 2>/dev/null || true
}

print_guest_rx_boundary_summary() {
    echo
    echo "guest RX boundary summary:"
    if [[ ! -f "$SERIAL_LOG" ]]; then
        echo "  serial log not present: $SERIAL_LOG"
        return
    fi
    grep -E \
        "virtio-net RX notification received|virtio-net poll_rx isr_status|virtio-net RX used completion|virtio-net RX front-door|virtio-net RX boundary|virtio-net RX dispatch consumed|virtio-net TCP SYN received" \
        "$SERIAL_LOG" 2>/dev/null | tail -n 80 || true
}

print_guest_tcp_lifecycle_summary() {
    echo
    echo "guest TCP/EventPort lifecycle summary:"
    if [[ ! -f "$SERIAL_LOG" ]]; then
        echo "  serial log not present: $SERIAL_LOG"
        return
    fi
    grep -E \
        "virtio-net TCP listener|virtio-net TCP endpoint|virtio-net TCP transition|virtio-net TCP released|virtio-net TCP accept failed|EventPort delivered HTTP request event|EventPort finished HTTP request event|HTTP network response TCP send|HTTP response deferred|HTTP deferred response TX completed|virtio-net TCP HTTP response bridge" \
        "$SERIAL_LOG" 2>/dev/null | tail -n 80 || true
}

wait_for_host_listener() {
    local port="$1"
    local pid="$2"
    local ticks=$((SMOKE_LISTENER_WAIT * 10))
    if [[ "$ticks" -lt 1 ]]; then
        ticks=1
    fi
    local i
    for ((i = 0; i < ticks; ++i)); do
        local state
        state="$(qemu_process_state "$pid")"
        if [[ "$state" == "exited_captured" || "$state" == "not_running" ]]; then
            echo "QEMU exited while waiting for host listener."
            return 2
        fi
        if port_is_listening "$port"; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

print_smoke_snapshot() {
    local label="$1"
    local pid="$2"
    echo
    echo "smoke snapshot: $label"
    echo "timestamp: $(now_utc)"
    echo "QEMU pid: ${pid:-none}"
    echo "QEMU state: $(qemu_process_state "${pid:-}")"
    echo "qemu_pid_visibility: $(qemu_pid_visibility "${pid:-}")"
    echo "qemu_state_source: $(qemu_state_source "${pid:-}")"
    echo "qemu_exit_confidence: $(qemu_exit_confidence "${pid:-}")"
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        echo "QEMU captured exit code: $(cat "$QEMU_EXIT_LOG")"
    else
        echo "QEMU captured exit code: not captured"
    fi
    if [[ -f "$QEMU_EXIT_REASON_LOG" ]]; then
        echo "QEMU captured exit reason: $(cat "$QEMU_EXIT_REASON_LOG")"
    else
        echo "QEMU captured exit reason: not captured"
    fi
    if port_is_listening "$HOST_HTTP_PORT"; then
        echo "HOST_HTTP_PORT listening: yes"
    else
        echo "HOST_HTTP_PORT listening: no"
    fi
    host_socket_state "$HOST_HTTP_PORT"
}

classify_smoke_result() {
    local curl_status="$1"
    local curl_output="$2"
    local qemu_state_before="$3"
    local qemu_state_after="$4"
    local listener_before="$5"
    local connected="$6"
    local rx_notifications_before="$7"
    local rx_notifications_after="$8"
    local rx_used_before="$9"
    local rx_used_after="${10}"
    local rx_boundary_before="${11}"
    local rx_boundary_after="${12}"
    local tcp_syn_before="${13}"
    local tcp_syn_after="${14}"
    local tcp_accept_before="${15}"
    local tcp_accept_after="${16}"

    echo
    echo "smoke classification:"
    if [[ "$qemu_state_before" == "unknown_no_pid" ||
          "$qemu_state_before" == "not_running" ||
          "$qemu_state_before" == "exited_captured" ]]; then
        classify_pre_curl_qemu_exit "$(pid_from_file || true)"
        return
    fi
    if [[ "$listener_before" != "yes" ]]; then
        echo "  2. Host forwarding never bound/listened before curl"
        if [[ "$qemu_state_before" == "unknown_unobservable" ]]; then
            echo "  note: QEMU PID visibility unknown due to permissions"
        fi
        return
    fi
    if [[ "$qemu_state_after" == "not_running" || "$qemu_state_after" == "exited_captured" ]]; then
        echo "  1. QEMU process exited/crashed during curl"
        local signal_line
        signal_line="$(qemu_stderr_signal_line)"
        if [[ -n "$signal_line" ]]; then
            echo "  qemu stderr: $signal_line"
        fi
        return
    fi
    if [[ "$connected" != "yes" ]]; then
        echo "  curl did not connect to the QEMU host listener"
        echo "  curl exit code: $curl_status"
        return
    fi
    if [[ "$rx_notifications_after" -eq "$rx_notifications_before" &&
          "$rx_used_after" -eq "$rx_used_before" &&
          "$rx_boundary_after" -eq "$rx_boundary_before" ]]; then
        echo "  3. Curl connected to QEMU host listener but guest never received RX"
        return
    fi
    if [[ "$tcp_syn_after" -eq "$tcp_syn_before" &&
          "$tcp_accept_after" -eq "$tcp_accept_before" ]]; then
        echo "  4. Guest received RX notification/descriptors but dropped before TCP SYN delivery"
        return
    fi
    echo "  5. Guest delivered SYN into TCP lifecycle"
    if [[ "$curl_status" -ne 0 ]]; then
        echo "  curl still failed after SYN delivery; inspect HTTP/TCP lifecycle summary"
    fi
    if [[ -f "$curl_output" ]]; then
        echo "  curl log: $curl_output"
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
    echo "QEMU acceleration: ${QEMU_ACCEL:-default/no explicit -accel}"
    echo "QEMU startup grace: ${QEMU_STARTUP_GRACE}s"
    echo "curl command: curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT http://127.0.0.1:$HOST_HTTP_PORT/"
    print_boot_artifact_info
    echo
    print_qemu_command
    echo

    local pid
    pid="$(pid_from_file || true)"
    echo "PID file: $PID_FILE"
    if [[ -f "$PID_FILE" ]]; then
        echo "PID file contents: $(cat "$PID_FILE")"
    else
        echo "PID file contents: not present"
    fi
    local qemu_state
    qemu_state="$(qemu_process_state "${pid:-}")"
    if [[ "$qemu_state" == "running" ]]; then
        echo "recorded QEMU: running pid $pid"
    elif [[ "$qemu_state" == "unknown_unobservable" && -n "${pid:-}" ]]; then
        echo "recorded QEMU: pid $pid visibility unknown from this shell"
        echo "recorded QEMU: process may still be alive when launched from a different privilege/session context"
    elif [[ "$qemu_state" == "exited_captured" && -n "${pid:-}" ]]; then
        echo "recorded QEMU: pid $pid exit captured by supervisor"
    elif [[ -n "${pid:-}" ]]; then
        echo "recorded QEMU: pid $pid is $qemu_state"
        if [[ ! -f "$QEMU_EXIT_LOG" ]]; then
            echo "recorded QEMU disappearance: no exit code captured; detached process may have been killed after startup"
        fi
    else
        echo "recorded QEMU: no pid file"
    fi

    local supervisor_pid
    supervisor_pid="$(supervisor_pid_from_file || true)"
    echo "Supervisor PID file: $SUPERVISOR_PID_FILE"
    if [[ -f "$SUPERVISOR_PID_FILE" ]]; then
        echo "Supervisor PID file contents: $(cat "$SUPERVISOR_PID_FILE")"
    else
        echo "Supervisor PID file contents: not present"
    fi
    local supervisor_state
    supervisor_state="$(process_state "${supervisor_pid:-}")"
    if [[ "$supervisor_state" == "running" ]]; then
        echo "recorded supervisor: running pid $supervisor_pid"
    elif [[ "$supervisor_state" == "unknown_unobservable" && -n "${supervisor_pid:-}" ]]; then
        echo "recorded supervisor: pid $supervisor_pid visibility unknown from this shell"
    elif [[ -n "${supervisor_pid:-}" ]]; then
        echo "recorded supervisor: pid $supervisor_pid is $supervisor_state"
    else
        echo "recorded supervisor: no pid file"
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
    if port_is_listening "$HOST_HTTP_PORT"; then
        echo "HOST_HTTP_PORT status: in use"
    else
        echo "HOST_HTTP_PORT status: no listener detected"
    fi
    echo "host port listeners:"
    port_listener_info "$HOST_HTTP_PORT"
    echo
    echo "QEMU stdout log: $QEMU_STDOUT_LOG"
    echo "QEMU stderr log: $QEMU_STDERR_LOG"
    echo "QEMU debug log: $QEMU_LOG"
    echo "QEMU exit log: $QEMU_EXIT_LOG"
    echo "QEMU exit reason log: $QEMU_EXIT_REASON_LOG"
    echo "QEMU lifecycle log: $QEMU_LIFECYCLE_LOG"
    echo "Supervisor stdout log: $SUPERVISOR_STDOUT_LOG"
    echo "Supervisor stderr log: $SUPERVISOR_STDERR_LOG"
    echo "Supervisor heartbeat log: $SUPERVISOR_HEARTBEAT_LOG"
    echo "Smoke report log: $SMOKE_REPORT_LOG"
    echo "Harness kill log: $HARNESS_KILL_LOG"
    if [[ -f "$QEMU_EXIT_LOG" ]]; then
        echo "QEMU last captured exit code: $(cat "$QEMU_EXIT_LOG")"
    else
        echo "QEMU last captured exit code: not captured"
    fi
    if [[ -f "$QEMU_EXIT_REASON_LOG" ]]; then
        echo "QEMU last captured exit reason: $(cat "$QEMU_EXIT_REASON_LOG")"
    else
        echo "QEMU last captured exit reason: not captured"
    fi
    diagnose_log_markers
    print_guest_rx_boundary_summary
    print_guest_tcp_lifecycle_summary
    if [[ -s "$QEMU_STDERR_LOG" ]] && grep -qi "host forwarding\\|hostfwd\\|Could not set up host forwarding" "$QEMU_STDERR_LOG"; then
        echo "QEMU stderr hostfwd setup error: yes"
    else
        echo "QEMU stderr hostfwd setup error: no"
    fi
    if [[ -s "$QEMU_STDERR_LOG" ]] && grep -qi "kvm\\|accelerator\\|accel\\|permission denied" "$QEMU_STDERR_LOG"; then
        echo "QEMU stderr acceleration/permission error: yes"
    else
        echo "QEMU stderr acceleration/permission error: no"
    fi
    classify_failure

    print_tail_if_present "serial log" "$SERIAL_LOG" 200
    print_tail_if_present "QEMU stderr log" "$QEMU_STDERR_LOG" 200
    print_tail_if_present "QEMU stdout log" "$QEMU_STDOUT_LOG" 200
    print_tail_if_present "QEMU debug log" "$QEMU_LOG" 200
    print_tail_if_present "QEMU lifecycle log" "$QEMU_LIFECYCLE_LOG" 200
    print_tail_if_present "Smoke report log" "$SMOKE_REPORT_LOG" 200
    print_tail_if_present "Harness kill log" "$HARNESS_KILL_LOG" 200
    print_tail_if_present "Supervisor heartbeat log" "$SUPERVISOR_HEARTBEAT_LOG" 20
    print_tail_if_present "Supervisor stderr log" "$SUPERVISOR_STDERR_LOG" 200
    print_tail_if_present "Supervisor stdout log" "$SUPERVISOR_STDOUT_LOG" 200
}

serial_has_virtio_readiness() {
    [[ -f "$SERIAL_LOG" ]] && grep -q "virtio-net readiness: device-discovered" "$SERIAL_LOG"
}

classify_failure() {
    echo
    echo "failure classification:"
    local current_pid
    current_pid="$(pid_from_file || true)"
    local current_state
    current_state="$(qemu_process_state "${current_pid:-}")"
    if [[ "$current_state" == "running" ]]; then
        echo "  QEMU is running; no early-exit failure classified"
        if [[ -f "$SERIAL_LOG" && -s "$SERIAL_LOG" ]]; then
            echo "  guest is emitting serial output"
        else
            echo "  guest has not emitted serial output yet"
        fi
        return
    elif [[ "$current_state" == "unknown_unobservable" ]]; then
        echo "  QEMU pid visibility is unknown from this shell; not classifying as disappeared"
        echo "  use listener checks, smoke report, or an escalated diagnose/stop for process truth"
        if [[ -f "$SERIAL_LOG" && -s "$SERIAL_LOG" ]]; then
            echo "  guest is emitting serial output"
        else
            echo "  guest serial output is not visible yet"
        fi
        return
    fi
    if [[ -f "$QEMU_EXIT_REASON_LOG" ]] && grep -q "preflight failed" "$QEMU_EXIT_REASON_LOG"; then
        echo "  $(cat "$QEMU_EXIT_REASON_LOG")"
        return
    fi
    if [[ -s "$QEMU_STDERR_LOG" ]] && grep -qi "Could not set up host forwarding\\|host forwarding\\|hostfwd" "$QEMU_STDERR_LOG"; then
        echo "  hostfwd/user-net setup failed"
    fi
    if [[ -s "$QEMU_STDERR_LOG" ]] && grep -qi "kvm\\|accelerator\\|accel\\|permission denied" "$QEMU_STDERR_LOG"; then
        echo "  possible KVM/acceleration/permission failure"
    fi
    if [[ -f "$QEMU_EXIT_REASON_LOG" || -n "$(qemu_stderr_signal_line)" ]]; then
        classify_pre_curl_qemu_exit "${current_pid:-}"
    elif [[ -s "$QEMU_LIFECYCLE_LOG" ]] &&
         grep -q "qemu launched pid=" "$QEMU_LIFECYCLE_LOG" &&
         ! grep -q "qemu exit status=" "$QEMU_LIFECYCLE_LOG" &&
         [[ -n "$(supervisor_pid_from_file || true)" ]] &&
         [[ "$(process_state "$(supervisor_pid_from_file || true)")" != "running" ]] &&
         [[ "$(process_state "$(supervisor_pid_from_file || true)")" != "unknown_unobservable" ]]; then
        echo "  supervisor disappeared before recording QEMU exit; detached process likely killed externally"
    elif [[ -n "$(pid_from_file || true)" ]] &&
         [[ "$(qemu_process_state "$(pid_from_file || true)")" != "running" ]] &&
         [[ "$(qemu_process_state "$(pid_from_file || true)")" != "unknown_unobservable" ]]; then
        echo "  QEMU launched but disappeared before the supervisor captured an exit reason"
    else
        echo "  no specific failure classified from current logs"
    fi
    if [[ -f "$SERIAL_LOG" && -s "$SERIAL_LOG" ]]; then
        echo "  guest emitted serial output before failure"
    else
        echo "  guest emitted no serial output before failure"
    fi
}

report_startup_failure() {
    local pid="$1"
    local status="$2"
    echo "QEMU startup failed."
    echo "QEMU pid: $pid"
    echo "QEMU exit code: $status"
    if [[ ! -f "$QEMU_EXIT_LOG" ]]; then
        write_exit_status "$status" "$pid"
    fi
    if is_pid_running "$pid"; then
        echo "QEMU still running after launch: yes"
    else
        echo "QEMU still running after launch: no"
    fi
    if serial_has_virtio_readiness; then
        echo "virtio readiness before exit: yes"
    else
        echo "virtio readiness before exit: no"
    fi
    diagnose
}

supervise() {
    mkdir -p "$BUILD_DIR"
    echo "$$" > "$SUPERVISOR_PID_FILE"
    lifecycle_note "supervisor started pid=$$"
    trap 'supervisor_signal_exit 15' TERM
    trap 'supervisor_signal_exit 2' INT
    trap 'supervisor_signal_exit 1' HUP
    trap 'status=$?; lifecycle_note "supervisor exit trap pid=$$ status=$status qemu_pid=${SUPERVISED_QEMU_PID:-unknown}"' EXIT
    build_qemu_args
    lifecycle_note "launching qemu command=$(format_command "$QEMU_BIN" "${QEMU_ARGS[@]}")"
    "$QEMU_BIN" "${QEMU_ARGS[@]}" >"$QEMU_STDOUT_LOG" 2>"$QEMU_STDERR_LOG" &
    local qemu_pid=$!
    SUPERVISED_QEMU_PID="$qemu_pid"
    echo "$qemu_pid" > "$PID_FILE"
    lifecycle_note "qemu launched pid=$qemu_pid"
    while [[ "$(process_state "$qemu_pid")" == "running" ]]; do
        echo "$(now_utc) supervisor pid=$$ waiting for qemu pid=$qemu_pid" > "$SUPERVISOR_HEARTBEAT_LOG"
        sleep 0.5
    done
    wait "$qemu_pid"
    local status=$?
    write_exit_status "$status" "$qemu_pid"
    lifecycle_note "supervisor exiting after qemu pid=$qemu_pid status=$status"
    exit "$status"
}

start() {
    mkdir -p "$BUILD_DIR"
    if ! preflight; then
        diagnose
        exit 1
    fi

    stop_all
    : > "$HARNESS_KILL_LOG"
    : > "$QEMU_LIFECYCLE_LOG"
    lifecycle_note "start requested detach=${NET_HTTP_DETACH:-0} port=$HOST_HTTP_PORT"
    if port_is_listening "$HOST_HTTP_PORT"; then
        echo "Host port $HOST_HTTP_PORT is already listening; refusing to start QEMU."
        echo "HOST_HTTP_PORT already in use before launch: yes"
        port_listener_info "$HOST_HTTP_PORT"
        diagnose
        exit 1
    fi
    echo "HOST_HTTP_PORT already in use before launch: no"

    : > "$SERIAL_LOG"
    : > "$QEMU_STDOUT_LOG"
    : > "$QEMU_STDERR_LOG"
    : > "$QEMU_LOG"
    : > "$SUPERVISOR_STDOUT_LOG"
    : > "$SUPERVISOR_STDERR_LOG"
    : > "$SUPERVISOR_HEARTBEAT_LOG"
    rm -f "$QEMU_EXIT_LOG"
    rm -f "$QEMU_EXIT_REASON_LOG"
    rm -f "$PID_FILE"
    rm -f "$SUPERVISOR_PID_FILE"
    write_qemu_command_log
    echo "Starting Moonshot QEMU HTTP hostfwd on 127.0.0.1:$HOST_HTTP_PORT -> guest $GUEST_HTTP_ADDR:$GUEST_HTTP_PORT"
    echo "Guest IPv4: $GUEST_HTTP_ADDR netmask $GUEST_NETMASK gateway/router $GUEST_GATEWAY"
    echo "QEMU -netdev: $QEMU_NETDEV_ARG"
    echo "QEMU acceleration: ${QEMU_ACCEL:-default/no explicit -accel}"
    print_qemu_command
    echo "Serial log: $SERIAL_LOG"
    echo "QEMU stdout log: $QEMU_STDOUT_LOG"
    echo "QEMU stderr log: $QEMU_STDERR_LOG"
    echo "QEMU debug log: $QEMU_LOG"
    print_boot_artifact_info

    if [[ "${NET_HTTP_DETACH:-0}" == "1" ]]; then
        lifecycle_note "starting detached supervisor"
        if command -v setsid >/dev/null 2>&1; then
            if setsid --help 2>&1 | grep -q -- " -f"; then
                lifecycle_note "detached supervisor launch method=setsid-fork"
                setsid -f "$0" supervise >"$SUPERVISOR_STDOUT_LOG" 2>"$SUPERVISOR_STDERR_LOG" < /dev/null &
            else
                lifecycle_note "detached supervisor launch method=setsid"
                setsid "$0" supervise >"$SUPERVISOR_STDOUT_LOG" 2>"$SUPERVISOR_STDERR_LOG" < /dev/null &
            fi
        else
            lifecycle_note "detached supervisor launch method=nohup"
            nohup "$0" supervise >"$SUPERVISOR_STDOUT_LOG" 2>"$SUPERVISOR_STDERR_LOG" < /dev/null &
        fi
        local supervisor_launcher_pid=$!
        echo "QEMU supervisor launcher pid: $supervisor_launcher_pid"
    else
        lifecycle_note "starting qemu directly in blocking mode"
        "$QEMU_BIN" "${QEMU_ARGS[@]}" >"$QEMU_STDOUT_LOG" 2>"$QEMU_STDERR_LOG" &
        local qemu_pid=$!
        echo "$qemu_pid" > "$PID_FILE"
        echo "QEMU pid: $qemu_pid"
    fi

    local qemu_pid=""
    local supervisor_pid=""
    supervisor_pid="$(supervisor_pid_from_file || true)"

    local ticks=$((QEMU_STARTUP_GRACE * 10))
    if [[ "$ticks" -lt 1 ]]; then
        ticks=1
    fi
    local i
    for ((i = 0; i < ticks; ++i)); do
        sleep 0.1
        qemu_pid="$(pid_from_file || true)"
        if [[ -n "$qemu_pid" ]] && qemu_definitely_exited "$qemu_pid"; then
            if [[ -f "$QEMU_EXIT_LOG" ]]; then
                report_startup_failure "$qemu_pid" "$(cat "$QEMU_EXIT_LOG")"
                exit "$(cat "$QEMU_EXIT_LOG")"
            fi
            if [[ "${NET_HTTP_DETACH:-0}" != "1" ]]; then
                local qemu_status=0
                wait "$qemu_pid"
                qemu_status=$?
                report_startup_failure "$qemu_pid" "$qemu_status"
                rm -f "$PID_FILE"
                exit "$qemu_status"
            fi
        fi
        if [[ "${NET_HTTP_DETACH:-0}" == "1" && -n "${supervisor_pid:-}" && "$(process_state "$supervisor_pid")" == "not_running" && -z "$qemu_pid" ]]; then
            echo "QEMU supervisor exited before writing QEMU PID."
            diagnose
            exit 1
        fi
        if serial_has_virtio_readiness; then
            break
        fi
    done

    qemu_pid="$(pid_from_file || true)"
    if [[ "$(qemu_process_state "${qemu_pid:-}")" == "running" ]]; then
        echo "QEMU still running after launch: yes"
    elif [[ "$(qemu_process_state "${qemu_pid:-}")" == "unknown_unobservable" ]]; then
        echo "QEMU still running after launch: visibility unknown"
    else
        echo "QEMU still running after launch: no"
    fi
    if serial_has_virtio_readiness; then
        echo "virtio readiness observed: yes"
    else
        echo "virtio readiness observed: no after ${QEMU_STARTUP_GRACE}s"
    fi
    echo "PID file: $PID_FILE"
    if [[ -f "$PID_FILE" ]]; then
        echo "PID file contents: $(cat "$PID_FILE")"
    else
        echo "PID file contents: not present"
    fi
    echo "smoke command: HOST_HTTP_PORT=$HOST_HTTP_PORT make smoke-net-http"
    echo "direct curl command: curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT http://127.0.0.1:$HOST_HTTP_PORT/"

    if [[ "${NET_HTTP_DETACH:-0}" == "1" ]]; then
        sleep 0.2
        qemu_pid="$(pid_from_file || true)"
        if qemu_definitely_exited "${qemu_pid:-}"; then
            echo "Detached QEMU exited after startup probe; supervisor should have captured the exit."
            if [[ -f "$QEMU_EXIT_LOG" ]]; then
                report_startup_failure "${qemu_pid:-unknown}" "$(cat "$QEMU_EXIT_LOG")"
                exit "$(cat "$QEMU_EXIT_LOG")"
            fi
            diagnose
            exit 1
        fi
        if ! serial_has_virtio_readiness; then
            echo "warning: detached QEMU is running but virtio readiness was not observed yet; use diagnose-net-http if smoke fails."
        fi
        return
    fi

    if ! serial_has_virtio_readiness; then
        echo "warning: QEMU is running but virtio readiness was not observed yet; keeping blocking mode attached for manual diagnostics."
    fi

    if qemu_definitely_exited "${qemu_pid:-}"; then
        echo "QEMU exited immediately; startup failed."
        diagnose
        exit 1
    fi

    trap 'stop_all; exit 130' INT TERM
    tail -n +1 -f "$SERIAL_LOG" &
    local tail_pid=$!
    wait "$qemu_pid"
    local status=$?
    if [[ "$(process_state "$tail_pid")" == "running" ]]; then
        send_logged_signal TERM "$tail_pid" "serial-log-tail" "start"
    fi
    wait "$tail_pid" 2>/dev/null || true
    rm -f "$PID_FILE"
    echo "QEMU exited with status $status"
    write_exit_status "$status" "$qemu_pid"
    if ! serial_has_virtio_readiness; then
        echo "QEMU exited before virtio readiness."
        diagnose
    fi
    exit "$status"
}

smoke() {
    mkdir -p "$BUILD_DIR"
    local url="http://127.0.0.1:$HOST_HTTP_PORT/"
    : > "$SMOKE_REPORT_LOG"
    echo "Running bounded HTTP smoke probe:"
    echo "curl -v --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT $url"

    local pid
    pid="$(pid_from_file || true)"
    local qemu_state_before
    qemu_state_before="$(qemu_process_state "${pid:-}")"
    if [[ -z "${pid:-}" ||
          "$qemu_state_before" == "unknown_no_pid" ||
          "$qemu_state_before" == "not_running" ||
          "$qemu_state_before" == "exited_captured" ]]; then
        echo "QEMU is not running before smoke probe; refusing to report this as a curl-only failure."
        print_smoke_snapshot "qemu-not-running-before-curl" "${pid:-}" | tee -a "$SMOKE_REPORT_LOG"
        {
            echo
            echo "smoke classification:"
            classify_pre_curl_qemu_exit "${pid:-}"
        } | tee -a "$SMOKE_REPORT_LOG"
        diagnose
        exit 1
    fi

    print_smoke_snapshot "before listener wait" "$pid" | tee -a "$SMOKE_REPORT_LOG"
    echo
    echo "Waiting up to ${SMOKE_LISTENER_WAIT}s for HOST_HTTP_PORT=$HOST_HTTP_PORT to listen before curl."
    local listener_status=0
    wait_for_host_listener "$HOST_HTTP_PORT" "$pid" || listener_status=$?
    if [[ "$listener_status" -eq 2 ]]; then
        echo "QEMU exited before host curl phase."
        print_smoke_snapshot "qemu-exited-before-curl" "$pid" | tee -a "$SMOKE_REPORT_LOG"
        {
            echo
            echo "smoke classification:"
            classify_pre_curl_qemu_exit "$pid"
        } | tee -a "$SMOKE_REPORT_LOG"
        print_tail_if_present "serial log" "$SERIAL_LOG" 200
        diagnose
        exit 1
    fi
    local listener_before="no"
    if [[ "$listener_status" -eq 0 ]]; then
        listener_before="yes"
        echo "HOST_HTTP_PORT listener readiness before curl: yes"
    else
        echo "HOST_HTTP_PORT listener readiness before curl: no"
        print_smoke_snapshot "listener-missing-before-curl" "$pid" | tee -a "$SMOKE_REPORT_LOG"
        {
            echo
            echo "smoke classification:"
            echo "  2. Host forwarding never bound/listened before curl"
            if [[ "$qemu_state_before" == "unknown_unobservable" ]]; then
                echo "  note: QEMU PID visibility unknown due to permissions"
            fi
        } | tee -a "$SMOKE_REPORT_LOG"
        diagnose
        exit 1
    fi

    if ! command -v curl >/dev/null 2>&1; then
        echo "curl is not available."
        diagnose
        exit 1
    fi

    local output="$BUILD_DIR/curl.out"
    local rx_notifications_before
    local rx_used_before
    local rx_boundary_before
    local tcp_syn_before
    local tcp_accept_before
    rx_notifications_before="$(serial_marker_count "virtio-net RX notification received")"
    rx_used_before="$(serial_marker_count "virtio-net RX used completion")"
    rx_boundary_before="$(serial_marker_count "virtio-net RX boundary")"
    tcp_syn_before="$(serial_marker_count "virtio-net TCP SYN received")"
    tcp_accept_before="$(serial_marker_count "virtio-net TCP listener SYN accepted")"

    local curl_start
    curl_start="$(now_utc)"
    echo "curl start time: $curl_start" | tee -a "$SMOKE_REPORT_LOG"
    echo "curl command: curl -v --fail --max-time $CURL_TIMEOUT --connect-timeout $CURL_CONNECT_TIMEOUT $url" | tee -a "$SMOKE_REPORT_LOG"
    curl -v --fail --max-time "$CURL_TIMEOUT" --connect-timeout "$CURL_CONNECT_TIMEOUT" "$url" >"$output" 2>&1
    local status=$?
    local curl_end
    curl_end="$(now_utc)"
    echo "curl end time: $curl_end" | tee -a "$SMOKE_REPORT_LOG"
    echo "curl exit code: $status" | tee -a "$SMOKE_REPORT_LOG"

    local qemu_state_after
    qemu_state_after="$(qemu_process_state "$pid")"
    local connected="no"
    if [[ -f "$output" ]] && grep -q "Connected to" "$output"; then
        connected="yes"
    fi
    local rx_notifications_after
    local rx_used_after
    local rx_boundary_after
    local tcp_syn_after
    local tcp_accept_after
    rx_notifications_after="$(serial_marker_count "virtio-net RX notification received")"
    rx_used_after="$(serial_marker_count "virtio-net RX used completion")"
    rx_boundary_after="$(serial_marker_count "virtio-net RX boundary")"
    tcp_syn_after="$(serial_marker_count "virtio-net TCP SYN received")"
    tcp_accept_after="$(serial_marker_count "virtio-net TCP listener SYN accepted")"

    print_smoke_snapshot "after curl" "$pid" | tee -a "$SMOKE_REPORT_LOG"
    {
        echo
        echo "guest marker deltas:"
        echo "  RX notifications: $rx_notifications_before -> $rx_notifications_after"
        echo "  RX descriptors: $rx_used_before -> $rx_used_after"
        echo "  RX boundary summaries: $rx_boundary_before -> $rx_boundary_after"
        echo "  TCP SYN front-door logs: $tcp_syn_before -> $tcp_syn_after"
        echo "  TCP SYN accepted logs: $tcp_accept_before -> $tcp_accept_after"
    } | tee -a "$SMOKE_REPORT_LOG"
    print_guest_rx_boundary_summary | tee -a "$SMOKE_REPORT_LOG"
    print_guest_tcp_lifecycle_summary | tee -a "$SMOKE_REPORT_LOG"
    classify_smoke_result \
        "$status" \
        "$output" \
        "$qemu_state_before" \
        "$qemu_state_after" \
        "$listener_before" \
        "$connected" \
        "$rx_notifications_before" \
        "$rx_notifications_after" \
        "$rx_used_before" \
        "$rx_used_after" \
        "$rx_boundary_before" \
        "$rx_boundary_after" \
        "$tcp_syn_before" \
        "$tcp_syn_after" \
        "$tcp_accept_before" \
        "$tcp_accept_after" | tee -a "$SMOKE_REPORT_LOG"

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

repeat_smoke() {
    mkdir -p "$BUILD_DIR"
    local url="http://127.0.0.1:$HOST_HTTP_PORT/"
    local label="${1:-repeat}"
    local count="${2:-$CURL_REPEAT_COUNT}"
    local timeout="${3:-$CURL_TIMEOUT}"
    local connect_timeout="${4:-$CURL_CONNECT_TIMEOUT}"
    local close_mode="${5:-0}"
    local pid
    pid="$(pid_from_file || true)"
    local qemu_state
    qemu_state="$(qemu_process_state "${pid:-}")"
    if [[ -z "${pid:-}" ||
          "$qemu_state" == "unknown_no_pid" ||
          "$qemu_state" == "not_running" ||
          "$qemu_state" == "exited_captured" ]]; then
        echo "QEMU is not running before repeated smoke probe."
        print_smoke_snapshot "repeat-qemu-not-running" "${pid:-}"
        diagnose
        exit 1
    fi

    echo "Running repeated HTTP smoke probe: label=$label count=$count url=$url timeout=$timeout connect_timeout=$connect_timeout close_mode=$close_mode"
    echo "Waiting up to ${SMOKE_LISTENER_WAIT}s for HOST_HTTP_PORT=$HOST_HTTP_PORT to listen before repeated curls."
    local listener_status=0
    wait_for_host_listener "$HOST_HTTP_PORT" "$pid" || listener_status=$?
    if [[ "$listener_status" -ne 0 ]]; then
        echo "HOST_HTTP_PORT listener readiness before repeated curls: no"
        print_smoke_snapshot "repeat-listener-missing" "$pid"
        print_tail_if_present "serial log" "$SERIAL_LOG" 240
        diagnose
        exit 1
    fi
    echo "HOST_HTTP_PORT listener readiness before repeated curls: yes"

    if ! command -v curl >/dev/null 2>&1; then
        echo "curl is not available."
        diagnose
        exit 1
    fi

    local i
    for ((i = 1; i <= count; ++i)); do
        local output="$BUILD_DIR/curl-$label-$i.out"
        local http_code
        local -a curl_args=(-sS --fail --max-time "$timeout" --connect-timeout "$connect_timeout" -o "$output" -w '%{http_code}')
        if [[ "$close_mode" == "1" ]]; then
            curl_args+=(--no-keepalive -H "Connection: close")
        fi
        echo "repeat curl $i/$count label=$label"
        http_code="$(curl "${curl_args[@]}" "$url" 2>"$BUILD_DIR/curl-$label-$i.err")"
        local status=$?
        if [[ "$status" -ne 0 || "$http_code" != "200" ]]; then
            echo "FAIL repeated smoke label=$label at curl $i: curl_status=$status http_code=${http_code:-none}"
            print_tail_if_present "curl stdout/body" "$output" 80
            print_tail_if_present "curl stderr" "$BUILD_DIR/curl-$label-$i.err" 80
            print_tail_if_present "serial log" "$SERIAL_LOG" 260
            diagnose
            exit 1
        fi
    done

    echo "PASS repeated net-http smoke probe; label=$label curls passed: $count"
}

cmd="${1:-}"
case "$cmd" in
    start) start ;;
    supervise) supervise ;;
    smoke) smoke ;;
    repeat-smoke) repeat_smoke repeat "$CURL_REPEAT_COUNT" "$CURL_TIMEOUT" "$CURL_CONNECT_TIMEOUT" 0 ;;
    repeat-smoke-close) repeat_smoke explicit-close 20 "$CURL_TIMEOUT" "$CURL_CONNECT_TIMEOUT" 1 ;;
    repeat-smoke-short-timeout) repeat_smoke short-timeout 20 "$CURL_SHORT_TIMEOUT" "$CURL_SHORT_CONNECT_TIMEOUT" 0 ;;
    stop) stop_all ;;
    diagnose) diagnose ;;
    *) usage; exit 2 ;;
esac
