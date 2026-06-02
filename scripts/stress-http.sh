#!/usr/bin/env bash
set -euo pipefail

# Basic HTTP stress test using hey in Docker.
# Keeps this intentionally simple and predictable.

HOST_HTTP_PORT="${HOST_HTTP_PORT:-8080}"
TARGET_URL="${TARGET_URL:-http://host.docker.internal:${HOST_HTTP_PORT}/}"
HOST_CHECK_URL="${HOST_CHECK_URL:-http://127.0.0.1:${HOST_HTTP_PORT}/}"
TOTAL_REQUESTS="${TOTAL_REQUESTS:-1000}"
CONCURRENCY="${CONCURRENCY:-20}"
DURATION="${DURATION:-}"

DOCKER_IMAGE="${DOCKER_IMAGE:-williamyeh/hey:latest}"

usage() {
  cat <<EOF
usage: $0 [run]

Environment overrides:
  TARGET_URL      Full URL (default: http://host.docker.internal:\${HOST_HTTP_PORT}/)
  HOST_HTTP_PORT  Host forwarded port if TARGET_URL is not set (default: 8080)
  TOTAL_REQUESTS  Total requests for count mode (default: 1000)
  CONCURRENCY     Number of concurrent workers (default: 20)
  DURATION        Optional duration mode, e.g. 30s (if set, ignores TOTAL_REQUESTS)
  DOCKER_IMAGE    hey image (default: williamyeh/hey:latest)

Examples:
  scripts/stress-http.sh
  TOTAL_REQUESTS=5000 CONCURRENCY=50 scripts/stress-http.sh
  DURATION=60s CONCURRENCY=100 scripts/stress-http.sh
EOF
}

require_docker() {
  if command -v docker >/dev/null 2>&1; then
    return 0
  fi

  local docker_desktop_bin="/c/Program Files/Docker/Docker/resources/bin"
  if [[ -x "$docker_desktop_bin/docker.exe" ]]; then
    PATH="$docker_desktop_bin:$PATH"
    export PATH
    return 0
  fi

  echo "docker not found on PATH"
  exit 1
}

precheck_target() {
  echo "[stress-http] precheck: $HOST_CHECK_URL"
  if ! curl -fsS --max-time 5 "$HOST_CHECK_URL" >/dev/null; then
    echo "[stress-http] target not responding."
    echo "[stress-http] If using VirtualBox path, run: scripts/virtualbox-net.sh stop && VBOX_NIC_TYPE=virtio scripts/virtualbox-net.sh start"
    exit 1
  fi
}

run_hey() {
  echo "[stress-http] target=$TARGET_URL image=$DOCKER_IMAGE"

  local mode_args=()
  if [[ -n "$DURATION" ]]; then
    mode_args=(-z "$DURATION")
    echo "[stress-http] mode=duration duration=$DURATION concurrency=$CONCURRENCY"
  else
    mode_args=(-n "$TOTAL_REQUESTS")
    echo "[stress-http] mode=count requests=$TOTAL_REQUESTS concurrency=$CONCURRENCY"
  fi

  MSYS2_ARG_CONV_EXCL='*' docker run --rm "$DOCKER_IMAGE" \
    -c "$CONCURRENCY" \
    "${mode_args[@]}" \
    "$TARGET_URL"
}

main() {
  local cmd="${1:-run}"
  case "$cmd" in
    run)
      require_docker
      precheck_target
      run_hey
      ;;
    -h|--help|help)
      usage
      ;;
    *)
      usage
      exit 1
      ;;
  esac
}

main "$@"
