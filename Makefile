LIMINE := third_party/limine

BUILD := build
ISO_ROOT := $(BUILD)/iso_root
ISO := $(BUILD)/moonshot.iso
QEMU_NETDEV ?= user,id=net0
QEMU_NET_DEVICE ?= virtio-net-pci,netdev=net0,disable-modern=on

HOST_TEST_BUILD := $(BUILD)/cpm-host-tests
FREESTANDING_BUILD := $(BUILD)/cmake-freestanding
MOONSHOT_TEST_BAD_KERNEL_ACCESS_CMAKE := OFF
MOONSHOT_HTTP_LIFECYCLE_TEST_CMAKE := OFF
MOONSHOT_SML_TEST_CMAKE := OFF

MOONSHOT_CMAKE ?= cmake
MOONSHOT_FREESTANDING_ENV_PREFIX :=
MOONSHOT_FREESTANDING_TOOLCHAIN_OPTIONS :=

ifeq ($(wildcard /c/msys64/ucrt64/bin/cmake.exe),/c/msys64/ucrt64/bin/cmake.exe)
MOONSHOT_CMAKE := /c/msys64/ucrt64/bin/cmake.exe
endif

ifeq ($(OS),Windows_NT)
MOONSHOT_CROSS_PREFIX ?= /home/melen/opt/cross
MOONSHOT_CROSS_BIN := $(MOONSHOT_CROSS_PREFIX)/bin
MOONSHOT_CROSS_CXX := $(MOONSHOT_CROSS_BIN)/x86_64-elf-g++.exe
ifneq ($(wildcard $(MOONSHOT_CROSS_CXX)),$(MOONSHOT_CROSS_CXX))
MOONSHOT_CROSS_CXX := $(MOONSHOT_CROSS_BIN)/x86_64-elf-g++
endif

ifneq ($(wildcard $(MOONSHOT_CROSS_CXX)),$(MOONSHOT_CROSS_CXX))
$(warning Moonshot cross compiler not found under $(MOONSHOT_CROSS_BIN); using host defaults)
else
FREESTANDING_BUILD := $(BUILD)/cmake-freestanding-cross
MOONSHOT_FREESTANDING_ENV_PREFIX := PATH="/c/msys64/ucrt64/bin:$(MOONSHOT_CROSS_BIN):$$PATH"
MOONSHOT_FREESTANDING_TOOLCHAIN_OPTIONS := \
	-DCMAKE_SYSTEM_NAME=Generic \
	-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
	-DCMAKE_C_STANDARD_LIBRARIES= \
	-DCMAKE_CXX_STANDARD_LIBRARIES= \
	-DCMAKE_CXX_COMPILER=$(MOONSHOT_CROSS_CXX) \
	-DCMAKE_AR=$(MOONSHOT_CROSS_BIN)/x86_64-elf-ar.exe \
	-DCMAKE_RANLIB=$(MOONSHOT_CROSS_BIN)/x86_64-elf-ranlib.exe \
	-DCMAKE_NM=$(MOONSHOT_CROSS_BIN)/x86_64-elf-nm.exe
endif
endif

ifeq ($(MOONSHOT_TEST_BAD_KERNEL_ACCESS),1)
MOONSHOT_TEST_BAD_KERNEL_ACCESS_CMAKE := ON
endif

ifeq ($(MOONSHOT_HTTP_LIFECYCLE_TEST),1)
MOONSHOT_HTTP_LIFECYCLE_TEST_CMAKE := ON
endif

ifeq ($(MOONSHOT_SML_TEST),1)
MOONSHOT_SML_TEST_CMAKE := ON
endif

FREESTANDING_CMAKE_OPTIONS := \
	-DMOONSHOT_BUILD_FREESTANDING_ELFS=ON \
	-DMOONSHOT_BUILD_HOST_TESTS=OFF \
	-DMOONSHOT_TEST_BAD_KERNEL_ACCESS=$(MOONSHOT_TEST_BAD_KERNEL_ACCESS_CMAKE) \
	-DMOONSHOT_HTTP_LIFECYCLE_TEST=$(MOONSHOT_HTTP_LIFECYCLE_TEST_CMAKE) \
	-DMOONSHOT_SML_TEST=$(MOONSHOT_SML_TEST_CMAKE)

.PHONY: all iso freestanding-elves run run-net-rx run-net-http run-virtualbox-net smoke-virtualbox-net stop-virtualbox-net smoke-net-http smoke-net-http-repeat smoke-net-http-repeat-100 smoke-net-http-repeat-close smoke-net-http-repeat-short-timeout stop-net-http stop-qemu diagnose-net-http probe-net run-metrics run-uefi test clean check-limine

all: $(ISO)

iso: $(ISO)

check-limine:
	@test -x "$(LIMINE)/limine" || (echo "Missing $(LIMINE)/limine"; exit 1)
	@test -f "$(LIMINE)/limine-bios.sys" || (echo "Missing $(LIMINE)/limine-bios.sys"; exit 1)
	@test -f "$(LIMINE)/limine-bios-cd.bin" || (echo "Missing $(LIMINE)/limine-bios-cd.bin"; exit 1)
	@test -f "$(LIMINE)/limine-uefi-cd.bin" || (echo "Missing $(LIMINE)/limine-uefi-cd.bin"; exit 1)
	@test -f "$(LIMINE)/BOOTX64.EFI" || (echo "Missing $(LIMINE)/BOOTX64.EFI"; exit 1)

$(BUILD):
	mkdir -p $(BUILD)

freestanding-elves: | $(BUILD)
	$(MOONSHOT_FREESTANDING_ENV_PREFIX) $(MOONSHOT_CMAKE) -S . -B $(FREESTANDING_BUILD) $(FREESTANDING_CMAKE_OPTIONS) $(MOONSHOT_FREESTANDING_TOOLCHAIN_OPTIONS)
	$(MOONSHOT_FREESTANDING_ENV_PREFIX) $(MOONSHOT_CMAKE) --build $(FREESTANDING_BUILD) --target kernel_elf hello_elf initial_web_response_elf

$(BUILD)/kernel.elf $(BUILD)/hello.elf $(BUILD)/initial_web_response.elf: freestanding-elves

$(HOST_TEST_BUILD)/CMakeCache.txt: CMakeLists.txt cmake/GetCPM.cmake | $(BUILD)
	cmake -S . -B $(HOST_TEST_BUILD)

test: | $(BUILD)
	cmake -S . -B $(HOST_TEST_BUILD) -DMOONSHOT_BUILD_FREESTANDING_ELFS=OFF -DMOONSHOT_BUILD_HOST_TESTS=ON
	cmake --build $(HOST_TEST_BUILD)
	ctest --test-dir $(HOST_TEST_BUILD) --output-on-failure

$(ISO): check-limine $(BUILD)/kernel.elf $(BUILD)/hello.elf $(BUILD)/initial_web_response.elf limine.conf
	rm -rf $(ISO_ROOT)
	mkdir -p $(ISO_ROOT)/boot/limine
	mkdir -p $(ISO_ROOT)/EFI/BOOT

	cp $(BUILD)/kernel.elf $(ISO_ROOT)/boot/kernel.elf
	cp $(BUILD)/hello.elf $(ISO_ROOT)/boot/hello.elf
	cp $(BUILD)/initial_web_response.elf $(ISO_ROOT)/boot/initial_web_response.elf
	cp limine.conf $(ISO_ROOT)/boot/limine/limine.conf

	cp $(LIMINE)/limine-bios.sys $(ISO_ROOT)/boot/limine/
	cp $(LIMINE)/limine-bios-cd.bin $(ISO_ROOT)/boot/limine/
	cp $(LIMINE)/limine-uefi-cd.bin $(ISO_ROOT)/boot/limine/
	cp $(LIMINE)/BOOTX64.EFI $(ISO_ROOT)/EFI/BOOT/BOOTX64.EFI

	xorriso -as mkisofs \
		-R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot \
		-boot-load-size 4 \
		-boot-info-table \
		--efi-boot boot/limine/limine-uefi-cd.bin \
		-efi-boot-part \
		--efi-boot-image \
		--protective-msdos-label \
		$(ISO_ROOT) \
		-o $(ISO)

	$(LIMINE)/limine bios-install $(ISO)

run: $(ISO)
	qemu-system-x86_64 \
		-M q35 \
		-cdrom $(ISO) \
		-netdev $(QEMU_NETDEV) \
		-device $(QEMU_NET_DEVICE) \
		-display none \
		-serial stdio \
		-no-reboot \
		-no-shutdown \
		-d int  \
		-d cpu_reset \
		-d guest_errors \
		-D qemu.log \
		-m 512M

run-net-rx:
	$(MAKE) run QEMU_NETDEV=socket,id=net0,udp=127.0.0.1:5556,localaddr=127.0.0.1:5555

run-net-http: $(ISO)
	@echo "Starting detached Moonshot HTTP QEMU harness; logs and exact QEMU command go under build/net-http."
	NET_HTTP_DETACH=1 scripts/net-http.sh start

run-virtualbox-net: $(ISO)
	scripts/virtualbox-net.sh start

smoke-virtualbox-net:
	scripts/virtualbox-net.sh smoke

stop-virtualbox-net:
	scripts/virtualbox-net.sh stop

smoke-net-http:
	@echo "Running Moonshot HTTP smoke probe against HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	scripts/net-http.sh smoke

smoke-net-http-repeat:
	@echo "Running repeated Moonshot HTTP smoke probe against HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	scripts/net-http.sh repeat-smoke

smoke-net-http-repeat-100:
	@echo "Running 100-curl Moonshot HTTP smoke probe against HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	CURL_REPEAT_COUNT=100 scripts/net-http.sh repeat-smoke

smoke-net-http-repeat-close:
	@echo "Running explicit-close Moonshot HTTP smoke probe against HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	scripts/net-http.sh repeat-smoke-close

smoke-net-http-repeat-short-timeout:
	@echo "Running short-timeout Moonshot HTTP smoke probe against HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	scripts/net-http.sh repeat-smoke-short-timeout

stop-net-http:
	@echo "Stopping Moonshot HTTP QEMU harness, if running."
	scripts/net-http.sh stop

stop-qemu: stop-net-http

diagnose-net-http:
	@echo "Diagnosing Moonshot HTTP QEMU harness for HOST_HTTP_PORT=$${HOST_HTTP_PORT:-8080}."
	scripts/net-http.sh diagnose

probe-net:
	scripts/probe-moonshot-net.py

run-metrics:
	scripts/moonshot_metrics_bridge.py

run-uefi: $(ISO)
	qemu-system-x86_64 \
		-M q35 \
		-bios /usr/share/OVMF/OVMF_CODE.fd \
		-cdrom $(ISO) \
		-netdev $(QEMU_NETDEV) \
		-device $(QEMU_NET_DEVICE) \
		-display none \
		-serial stdio \
		-no-reboot \
		-no-shutdown \
		-m 512M

clean:
	rm -rf $(BUILD)
