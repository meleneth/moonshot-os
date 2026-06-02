# AGENTS.md

Guidance for coding agents working in this repository.

## Project Shape

Moonshot is an experimental x86_64 freestanding C++ operating system. It explores a capability-oriented, invocation-driven execution model for async/web-service-style workloads.

Important directories:

- `kernel/`: freestanding kernel code.
- `user/`: freestanding ring-3 userspace services and the tiny user runtime.
- `shared/`: ABI definitions shared by kernel and userspace.
- `tests/`: hosted Catch2 tests for pure kernel policy and parsing logic.
- `scripts/`: host-side tools, metrics bridge, and network test helpers.
- `observability/`: Prometheus/Grafana configuration.
- `third_party/`: external dependencies such as Limine and SML.
- `build/`: generated build products.

## Core Architectural Principals
Moonshot is intentionally capability-oriented and invocation-oriented.

Prefer:

  explicit authority
  typed contexts
  event delivery
  suspend/resume execution
  loaned memory
  lifecycle enforcement

Avoid:

  ambient authority
  global singleton access
  integer handle APIs
  hidden ownership transfer
  blocking execution
  process-global privilege

When designing new features, first ask:

  What capability owns this authority?
  What invocation owns this work?
  What event resumes it?
  What lifecycle governs it?

## State Machines

Moonshot prefers explicit state machines for lifecycle-oriented behavior.

Examples include:

- invocation lifecycle
- capability lifecycle
- response lifecycle
- protocol state machines
- event delivery lifecycles

Boost.Ext SML is an approved implementation tool and has been validated under:

-ffreestanding
-fno-exceptions
-fno-rtti
-nostdlib

Prefer SML over large switch statements when modeling well-defined state transitions.

State machines should describe transitions and actions.

They should not own:
- memory
- buffers
- I/O
- capabilities
- resource lifetime

## Build And Test

Primary commands:

```bash
make
make run
make run-net-rx
make run-metrics
make run-uefi
make test
make clean
```

`make` builds `build/moonshot.iso` from:

- `build/kernel.elf`
- `build/hello.elf`
- `build/initial_web_response.elf`

`make test` configures and runs hosted Catch2 tests through CMake in `build/cpm-host-tests`.

The normal QEMU run target uses serial stdio. Most runtime diagnostics appear there.

## MSYS2 Timing And Shell Notes

On Windows/MSYS2 hosts, command runtime can vary more than on Linux due to shell startup, path translation, and first-run configure costs.

Use these rough timings when choosing command timeouts:

- `cmake -S . -B build/cmake-freestanding ...`: usually 5-30s, up to 60s on cold cache.
- `cmake --build build/cmake-freestanding --target kernel_elf hello_elf initial_web_response_elf`: usually 10-90s.
- `make` (full ISO path): usually 30-180s, depending on cache state and Limine copy/ISO tooling.
- `make test`: usually 30-180s after initial Catch2 download; first run can take several minutes.

For agent-driven terminal execution on MSYS2, prefer generous timeout caps:

- configure/build commands: 10-20 minutes (`600000` to `1200000` ms)
- first-run hosted test setup: 20-30 minutes if CPM downloads are expected

MSYS2 shells may not include CMake on PATH in stripped shell modes. If needed, prepend one of:

- `/c/msys64/ucrt64/bin` (MSYS2 UCRT64 CMake)
- `/c/Program Files/CMake/bin` (Windows CMake)

If an interactive SSH/passphrase prompt appears during `make` or CMake configure, treat it as an environment credential issue and report it clearly before retrying.

## External Tooling

This project expects Debian-like host tooling:

- `build-essential`
- `clang`
- `lld`
- `xorriso`
- `qemu-system-x86`
- `mtools`
- `git`
- `python3`

Limine must exist at `third_party/limine`, and `kernel/limine.h` is copied from that checkout. If a full ISO build fails early, check Limine setup before changing source.

Hosted tests use CPM to fetch Catch2. If dependency download is blocked by the environment, report that clearly instead of replacing the dependency flow.

## Freestanding Constraints

Kernel and userspace are built freestanding with:

- `-ffreestanding`
- `-fno-exceptions`
- `-fno-rtti`
- `-fno-stack-protector`
- `-fno-pie -no-pie`
- `-nostdlib -static`
- no red zone, MMX, SSE, or SSE2

Do not introduce dependencies on heap allocation, exceptions, RTTI, dynamic initialization requirements, or hosted runtime facilities in kernel or userspace paths. Avoid standard library containers and algorithms in freestanding code unless the build already proves that exact use is safe.

The kernel link step explicitly rejects unresolved runtime support such as:

- `malloc`
- `free`
- `operator new`
- `operator delete`
- exception machinery
- RTTI/typeinfo/vtables
- `__cxa_pure_virtual`

Prefer fixed-size buffers, explicit bounds checks, plain structs, and small deterministic helpers.

## ABI Rules

The kernel/userspace contract lives in `shared/moonshot_abi.hpp`. Keep this file conservative:

- Treat changes as ABI changes that must be coordinated on both sides.
- Update kernel dispatch, user runtime wrappers, and tests together.
- Preserve explicit integer sizes and layout-friendly structs.
- Keep capability IDs, operation selectors, and return codes stable unless the task is explicitly an ABI migration.

Userspace calls the kernel through `int $0x80` in `user/moonshot_runtime.hpp`.

Register convention:

- `rax`: ABI number, and return value.
- `rdi`: capability for `ABI_CAP_INVOKE`, or legacy arg0.
- `rsi`: selector for `ABI_CAP_INVOKE`, or legacy arg1.
- `rdx`: arg0.
- `rcx`: arg1.
- `r8`: arg2.

Current capability model includes HTTP service/request/response, log, delay service, and event port capabilities. Authority should stay explicit; do not add ambient global access when a capability-mediated operation fits.

## Execution Model

Moonshot is invocation-oriented:

```text
event -> invocation -> capability operations -> completion events -> response
```

The HTTP path currently demonstrates:

- request-line ingress from serial/network/synthetic sources,
- parsing into immutable request mappings,
- accepting an invocation from a resident userspace service,
- response lifecycle enforcement,
- optional delay suspension/resumption through events,
- response completion and capability invalidation.

When changing lifecycle behavior, preserve these invariants:

- Request data exposed to userspace is immutable.
- Request view spans must stay inside request storage.
- Only one pending/active HTTP invocation is allowed by the current model.
- Response headers are mutable only before body writes.
- `Finish` invalidates response capability use.
- `Writev` must validate count, pointer shape, span pointers, and total-size overflow.

## Coding Style

Use the existing simple C++20 style:

- `#pragma once` in headers.
- Small namespaces per subsystem, such as `http_lifecycle`, `http_ingress`, `metrics`, and `moonshot`.
- `constexpr` constants for protocol limits and fixed addresses.
- Explicit `uint64_t`, `uint32_t`, `size_t`, and pointer casts where ABI or hardware boundaries require them.
- Early returns for validation failures.
- Manual loops over buffers in freestanding code.
- Designated initializers are common for simple structs.

Keep comments sparse and useful. Prefer naming and local helper functions over explanatory comments for straightforward code.

## Testing Guidance

Add or update hosted tests in `tests/http_pure_tests.cpp` when changing pure logic in:

- HTTP request parsing.
- HTTP ingress validation.
- HTTP response lifecycle.
- writev validation.
- ring buffer behavior.
- delay queue behavior.
- metrics frame encoding.

Run `make test` for policy/parser/lifecycle changes. Run `make` for freestanding build/link validation when touching kernel, user, shared ABI, linker scripts, or build flags.

For behavior that only appears under QEMU, use the relevant run target and inspect serial output:

- `make run`
- `make run-net-rx`
- `make run-uefi`

## Metrics And Observability

Metrics are encoded explicitly in `kernel/metrics.cpp` and bridged by `scripts/moonshot_metrics_bridge.py`. Keep frame formats little-endian and versioned. When adding counters, update enum definitions, frame writing expectations, and tests together.

## Networking

The default QEMU network device is virtio-net PCI with legacy mode:

```make
QEMU_NETDEV ?= user,id=net0
QEMU_NET_DEVICE ?= virtio-net-pci,netdev=net0,disable-modern=on
```

`make run-net-rx` switches to UDP socket networking on localhost ports 5555/5556. Keep host-side scripts compatible with those defaults unless the task is specifically to change the test harness.

## Safe Change Practices

- Read the relevant kernel, user, shared, and test files before editing ABI or lifecycle behavior.
- Keep changes tightly scoped; this repo is intentionally small and direct.
- Do not commit generated `build/` artifacts.
- Do not vendor new dependencies casually, especially into freestanding paths.
- Do not replace the Makefile/CMake split unless explicitly asked.
- If a command fails because Limine, QEMU, OVMF, or network access is unavailable, report the environment limitation and include what did run.

## Ownership And Copies

Moonshot prefers loaned and borrowed views over copying.

When data already exists in kernel-owned storage:

- expose immutable views where possible
- validate bounds explicitly
- preserve ownership boundaries
- avoid copies unless ownership transfer or lifetime extension requires them

Copies should be intentional and justified.

Zero-copy is a design goal, not a strict requirement.
Correctness and ownership invariants take priority.
