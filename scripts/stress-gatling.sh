#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${GATLING_BUILD_DIR:-$ROOT_DIR/build/gatling}"
SIM_DIR="$BUILD_DIR/simulations"
RESULTS_DIR="$BUILD_DIR/results"

GATLING_IMAGE="${GATLING_IMAGE:-denvazh/gatling:latest}"
HOST_HTTP_PORT="${HOST_HTTP_PORT:-8080}"
TARGET_BASE_URL="${TARGET_BASE_URL:-http://host.docker.internal:${HOST_HTTP_PORT}}"

GATLING_USERS="${GATLING_USERS:-50}"
GATLING_RAMP_SEC="${GATLING_RAMP_SEC:-10}"
GATLING_RATE_PER_SEC="${GATLING_RATE_PER_SEC:-100}"
GATLING_DURATION_SEC="${GATLING_DURATION_SEC:-30}"

SCENARIO_CLASS="MoonshotStressSimulation"
SCENARIO_FILE="$SIM_DIR/${SCENARIO_CLASS}.scala"

usage() {
    cat <<EOF
usage: $0 [run]

Environment overrides:
  HOST_HTTP_PORT        Target host port (default: 8080)
  TARGET_BASE_URL       Full base URL (default: http://host.docker.internal:\${HOST_HTTP_PORT})
  GATLING_IMAGE         Docker image (default: denvazh/gatling:latest)
  GATLING_USERS         Ramp-up users (default: 50)
  GATLING_RAMP_SEC      Ramp-up seconds (default: 10)
  GATLING_RATE_PER_SEC  Steady request rate per second (default: 100)
  GATLING_DURATION_SEC  Steady phase duration seconds (default: 30)
  GATLING_BUILD_DIR     Output root (default: build/gatling)

Example:
  HOST_HTTP_PORT=8080 GATLING_USERS=100 GATLING_RATE_PER_SEC=250 scripts/stress-gatling.sh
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
  echo "If Docker Desktop is installed, start it and ensure docker CLI is available."
  exit 1
}

generate_simulation() {
  rm -rf "$SIM_DIR"
  mkdir -p "$(dirname "$SCENARIO_FILE")"
    mkdir -p "$RESULTS_DIR"

    cat > "$SCENARIO_FILE" <<EOF
import scala.concurrent.duration._
import io.gatling.core.Predef._
import io.gatling.http.Predef._

class ${SCENARIO_CLASS} extends Simulation {
  private val users = ${GATLING_USERS}
  private val rampSec = ${GATLING_RAMP_SEC}
  private val durationSec = ${GATLING_DURATION_SEC}
  private val targetRatePerSec = ${GATLING_RATE_PER_SEC}
  private val paceMs = math.max(1, ((1000.0 * users) / math.max(1, targetRatePerSec)).toInt)

  private val httpProtocol = http
    .baseUrl("${TARGET_BASE_URL}")
    .acceptHeader("*/*")
    .userAgentHeader("moonshot-gatling")

  private val scn = scenario("moonshot_http_stress")
    .during(durationSec) {
      pace(paceMs.milliseconds)
        .exec(
          http("get_root")
            .get("/")
            .check(status.in(200, 204))
        )
    }

  setUp(
    scn.inject(rampUsers(users) during (rampSec.seconds))
  ).protocols(httpProtocol)
}
EOF
}

run_gatling() {
    local run_desc
    run_desc="moonshot-vbox-$(date +%Y%m%d-%H%M%S)"

    echo "[moonshot] Target: $TARGET_BASE_URL"
    echo "[moonshot] Image:  $GATLING_IMAGE"
    echo "[moonshot] Users:  $GATLING_USERS (ramp ${GATLING_RAMP_SEC}s), rate ${GATLING_RATE_PER_SEC}/s for ${GATLING_DURATION_SEC}s"

    MSYS2_ARG_CONV_EXCL='*' docker run --rm \
        -v "$SIM_DIR:/opt/gatling/user-files/simulations" \
        -v "$RESULTS_DIR:/opt/gatling/results" \
        "$GATLING_IMAGE" \
      -s "$SCENARIO_CLASS" \
        -rf /opt/gatling/results \
      -rd "$run_desc"

    echo "[moonshot] Gatling results: $RESULTS_DIR"
}

main() {
    local cmd="${1:-run}"
    case "$cmd" in
        run)
            require_docker
            generate_simulation
            run_gatling
            ;;
        -h|--help|help)
            usage
            ;;
        *)
            echo "unknown command: $cmd"
            usage
            exit 1
            ;;
    esac
}

main "$@"
