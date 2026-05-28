#!/usr/bin/env bash
set -euo pipefail

VERSION="12.3.2"
URL="https://github.com/Limine-Bootloader/Limine/releases/download/v${VERSION}/limine-binary.tar.gz"
rm -rf third_party/limine
mkdir -p third_party/limine

curl -L "$URL" | tar -xz --strip-components=1 -C third_party/limine
make -C third_party/limine

URL="https://raw.githubusercontent.com/Limine-Bootloader/limine-protocol/refs/heads/trunk/include/limine.h"
curl -L "$URL" -o kernel/limine.h
