#!/usr/bin/env bash
set -u

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${MOONSHOT_VBOX_DIR:-$ROOT_DIR/build/virtualbox-net}"
ISO="${MOONSHOT_ISO:-$ROOT_DIR/build/moonshot.iso}"
VM_NAME="${VBOX_VM_NAME:-moonshot-net}"
OSTYPE="${VBOX_OSTYPE:-Other_64}"
NIC_MODE="${VBOX_NIC_MODE:-nat}"
NIC_TYPE="${VBOX_NIC_TYPE:-default}"
HOST_HTTP_PORT="${HOST_HTTP_PORT:-8080}"
GUEST_HTTP_ADDR="${GUEST_HTTP_ADDR:-10.0.2.15}"
GUEST_HTTP_PORT="${GUEST_HTTP_PORT:-80}"
CURL_TIMEOUT="${CURL_TIMEOUT:-8}"
CURL_CONNECT_TIMEOUT="${CURL_CONNECT_TIMEOUT:-2}"
SERIAL_LOG="$BUILD_DIR/serial.log"
VM_INFO_LOG="$BUILD_DIR/vbox.showvminfo.log"
SMOKE_LOG="$BUILD_DIR/smoke.log"

usage() {
    cat <<EOF
usage: $0 {create|start|stop|status|smoke|serial-tail|destroy}

Environment:
  VBOX_VM_NAME=$VM_NAME
  VBOX_OSTYPE=$OSTYPE
  VBOX_NIC_MODE=$NIC_MODE
  VBOX_NIC_TYPE=$NIC_TYPE
  HOST_HTTP_PORT=$HOST_HTTP_PORT
  GUEST_HTTP_ADDR=$GUEST_HTTP_ADDR
  GUEST_HTTP_PORT=$GUEST_HTTP_PORT
  MOONSHOT_VBOX_DIR=$BUILD_DIR

VBOX_NIC_TYPE examples:
  default  leave VirtualBox's adapter type unset and record what it picks
  virtio   paravirtualized network adapter
  82540EM  Intel PRO/1000 MT Desktop, a common VirtualBox e1000 target
  82545EM  Intel PRO/1000 MT Server
  82543GC  Intel PRO/1000 T Server
  Am79C973 PCnet-FAST III
EOF
}

require_vboxmanage() {
    if ! command -v VBoxManage >/dev/null 2>&1; then
        echo "VBoxManage not found. Install VirtualBox or put VBoxManage on PATH."
        return 1
    fi
}

require_iso() {
    if [[ ! -s "$ISO" ]]; then
        echo "Missing ISO: $ISO"
        echo "Run make first."
        return 1
    fi
}

vm_exists() {
    VBoxManage showvminfo "$VM_NAME" >/dev/null 2>&1
}

apply_nic_type() {
    case "$NIC_TYPE" in
        default)
            ;;
        virtio|82540EM|82545EM|82543GC|Am79C970A|Am79C973)
            VBoxManage modifyvm "$VM_NAME" --nictype1 "$NIC_TYPE"
            ;;
        *)
            echo "Unsupported VBOX_NIC_TYPE=$NIC_TYPE"
            return 1
            ;;
    esac
}

create_vm() {
    mkdir -p "$BUILD_DIR"
    require_vboxmanage || return 1
    require_iso || return 1

    if ! vm_exists; then
        VBoxManage createvm --name "$VM_NAME" --ostype "$OSTYPE" --register --basefolder "$BUILD_DIR"
    fi

    VBoxManage modifyvm "$VM_NAME" \
        --memory 512 \
        --boot1 dvd \
        --boot2 none \
        --boot3 none \
        --boot4 none \
        --nic1 "$NIC_MODE" \
        --cableconnected1 on \
        --uart1 0x3f8 4 \
        --uartmode1 file "$SERIAL_LOG"
    apply_nic_type || return 1

    VBoxManage storagectl "$VM_NAME" --name IDE --add ide --controller PIIX4 >/dev/null 2>&1 || true
    VBoxManage storageattach "$VM_NAME" \
        --storagectl IDE \
        --port 0 \
        --device 0 \
        --type dvddrive \
        --medium "$ISO"

    if [[ "$NIC_MODE" == "nat" ]]; then
        VBoxManage modifyvm "$VM_NAME" --natpf1 delete moonshot-http >/dev/null 2>&1 || true
        VBoxManage modifyvm "$VM_NAME" \
            --natpf1 "moonshot-http,tcp,127.0.0.1,$HOST_HTTP_PORT,$GUEST_HTTP_ADDR,$GUEST_HTTP_PORT"
    fi

    VBoxManage showvminfo "$VM_NAME" --details > "$VM_INFO_LOG"
    echo "VirtualBox VM ready: $VM_NAME"
    echo "VM info: $VM_INFO_LOG"
    echo "Serial log: $SERIAL_LOG"
}

start_vm() {
    create_vm || return 1
    VBoxManage startvm "$VM_NAME" --type headless
}

stop_vm() {
    require_vboxmanage || return 1
    if vm_exists; then
        VBoxManage controlvm "$VM_NAME" poweroff >/dev/null 2>&1 || true
    fi
}

status_vm() {
    require_vboxmanage || return 1
    if ! vm_exists; then
        echo "VM not registered: $VM_NAME"
        return 1
    fi
    VBoxManage showvminfo "$VM_NAME" --machinereadable | grep -E '^(name=|ostype=|VMState=|nic1=|nictype1=|Forwarding)' || true
    echo "Serial log: $SERIAL_LOG"
}

smoke() {
    mkdir -p "$BUILD_DIR"
    echo "curl http://127.0.0.1:$HOST_HTTP_PORT/" | tee "$SMOKE_LOG"
    curl -fsS \
        --max-time "$CURL_TIMEOUT" \
        --connect-timeout "$CURL_CONNECT_TIMEOUT" \
        "http://127.0.0.1:$HOST_HTTP_PORT/" | tee -a "$SMOKE_LOG"
}

serial_tail() {
    if [[ -f "$SERIAL_LOG" ]]; then
        tail -n 120 "$SERIAL_LOG"
    else
        echo "Serial log not present: $SERIAL_LOG"
    fi
}

destroy_vm() {
    stop_vm || true
    if vm_exists; then
        VBoxManage unregistervm "$VM_NAME" --delete
    fi
}

case "${1:-}" in
    create)
        create_vm
        ;;
    start)
        start_vm
        ;;
    stop)
        stop_vm
        ;;
    status)
        status_vm
        ;;
    smoke)
        smoke
        ;;
    serial-tail)
        serial_tail
        ;;
    destroy)
        destroy_vm
        ;;
    *)
        usage
        exit 1
        ;;
esac
