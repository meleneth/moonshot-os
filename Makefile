LIMINE := third_party/limine

BUILD := build
ISO_ROOT := $(BUILD)/iso_root
ISO := $(BUILD)/moonshot.iso
QEMU_NETDEV ?= user,id=net0
QEMU_NET_DEVICE ?= virtio-net-pci,netdev=net0,disable-modern=on

CXX := g++
NM := nm

KERNEL_BASE_SRCS := $(filter-out kernel/sml_smoke.cpp,$(shell find kernel -name '*.cpp' | sort))
KERNEL_SRCS := $(KERNEL_BASE_SRCS)
KERNEL_EXTRA_DEPS :=
HOST_TEST_BUILD := $(BUILD)/cpm-host-tests

KERNEL_CXXFLAGS := -std=c++20 -ffreestanding -fno-exceptions -fno-rtti \
	-fno-stack-protector -fno-pie -no-pie \
	-mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
	-Wall -Wextra -O2 -g \
	-nostdlib -static \
	-DMOONSHOT_KERNEL_ABI \
	-Ithird_party/sml/include

USER_CXXFLAGS := -std=c++20 -ffreestanding -fno-exceptions -fno-rtti \
	-fno-stack-protector -fno-pie -no-pie \
	-mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
	-Wall -Wextra -O2 -g \
	-nostdlib -static

ifeq ($(MOONSHOT_TEST_BAD_KERNEL_ACCESS),1)
USER_CXXFLAGS += -DMOONSHOT_TEST_BAD_KERNEL_ACCESS
endif

ifeq ($(MOONSHOT_HTTP_LIFECYCLE_TEST),1)
USER_CXXFLAGS += -DMOONSHOT_HTTP_LIFECYCLE_TEST
endif

ifeq ($(MOONSHOT_SML_TEST),1)
KERNEL_SRCS += kernel/sml_smoke.cpp
KERNEL_CXXFLAGS += -DMOONSHOT_SML_TEST
KERNEL_EXTRA_DEPS += third_party/sml/include/boost/sml.hpp
endif

.PHONY: all iso run run-net-rx run-net-http run-virtualbox-net smoke-virtualbox-net stop-virtualbox-net smoke-net-http smoke-net-http-repeat smoke-net-http-repeat-100 smoke-net-http-repeat-close smoke-net-http-repeat-short-timeout stop-net-http stop-qemu diagnose-net-http probe-net run-metrics run-uefi test clean check-limine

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

$(BUILD)/hello.elf: user/hello.cpp user/moonshot_runtime.hpp user/user_linker.ld shared/moonshot_abi.hpp | $(BUILD)
	$(CXX) $(USER_CXXFLAGS) -Ishared -T user/user_linker.ld -o $@ user/hello.cpp

$(BUILD)/initial_web_response.elf: user/initial_web_response.cpp user/moonshot_runtime.hpp user/user_linker.ld shared/moonshot_abi.hpp | $(BUILD)
	$(CXX) $(USER_CXXFLAGS) -Ishared -T user/user_linker.ld -o $@ user/initial_web_response.cpp

$(BUILD)/kernel.elf: $(KERNEL_SRCS) $(KERNEL_EXTRA_DEPS) kernel/linker.ld kernel/limine.h shared/moonshot_abi.hpp | $(BUILD)
	$(CXX) $(KERNEL_CXXFLAGS) -Ikernel -Ishared -T kernel/linker.ld -o $@ $(KERNEL_SRCS)
	@if $(NM) -C -u $@ | grep -E '(^|[[:space:]])(malloc|free|operator new|operator delete|__cxa_throw|__cxa_allocate_exception|__gxx_personality_v0|typeinfo|vtable|__cxa_pure_virtual)($|[[:space:]])'; then \
		echo "kernel link requires forbidden runtime support"; \
		exit 1; \
	fi

$(HOST_TEST_BUILD)/CMakeCache.txt: CMakeLists.txt cmake/GetCPM.cmake | $(BUILD)
	cmake -S . -B $(HOST_TEST_BUILD)

test: | $(BUILD)
	cmake -S . -B $(HOST_TEST_BUILD)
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
