# Moonshot OS

Moonshot is an experimental x86_64 freestanding C++ operating system exploring a capability-oriented, invocation-driven execution model.

Rather than treating processes, threads, sockets, and file descriptors as the primary abstractions, Moonshot is being built around:

* typed capabilities
* explicit authority transfer
* event-driven execution
* invocation-scoped lifetimes
* suspend/resume semantics
* loaned memory
* ownership-aware APIs
* zero-copy data access where practical

Moonshot is not attempting to be a Unix replacement.

It is an exploration of what a modern asynchronous capability-oriented operating system might look like if designed around web services, observability, and explicit causality from the beginning.

---

# Current Capabilities

Moonshot currently supports:

* booting via Limine under QEMU
* freestanding x86_64 kernel execution
* ring-3 userspace ELF modules
* typed capability invocation ABI
* immutable request mappings
* request and response capability lifecycles
* resident userspace services
* event-driven invocation delivery
* invocation suspension and resumption
* kernel timer events
* virtio-net ingress and egress through QEMU socket networking
* minimal Ethernet/ARP/IPv4/TCP dispatch for HTTP request/response flow
* custom Ethernet protocol experimentation
* Prometheus/Grafana metrics export through a host bridge
* hosted Catch2 coverage for kernel policy logic
* optional Boost.Ext SML integration under freestanding kernel constraints

The system has already demonstrated:

```text
network ingress
→ invocation
→ capability operation
→ invocation suspended
→ completion event
→ invocation resumed
→ response
```

which forms the foundation for future asynchronous services.

---

# Expected Tools

On Debian-ish hosts:

```bash
sudo apt install \
  build-essential \
  clang \
  lld \
  xorriso \
  qemu-system-x86 \
  mtools \
  git \
  python3
```

You also need Limine checked out into `third_party/limine`:

```bash
git clone https://github.com/limine-bootloader/limine.git third_party/limine
make -C third_party/limine
cp third_party/limine/limine.h kernel/limine.h
```

## Windows Quickstart (MSYS2)

This repository supports building and running from Windows with MSYS2 using an x86_64-elf cross toolchain.

Expected setup on this repo's current path:

- cross toolchain binaries under `/home/melen/opt/cross/bin` (for example `x86_64-elf-g++.exe`)
- MSYS2 UCRT64 installed (`/c/msys64/ucrt64/bin`)
- VirtualBox installed (`/c/Program Files/Oracle/VirtualBox`)
- Docker Desktop installed for load testing

Build freestanding ELFs:

```bash
make freestanding-elves
```

Build ISO and run in VirtualBox (virtio NIC recommended):

```bash
PATH="/c/Program Files/Oracle/VirtualBox:$PATH" VBOX_NIC_TYPE=virtio make run-virtualbox-net
```

Smoke check:

```bash
scripts/virtualbox-net.sh smoke
```

Simple HTTP stress test (Docker + hey):

```bash
TOTAL_REQUESTS=5000 CONCURRENCY=50 scripts/stress-http.sh
```

If the HTTP endpoint becomes unresponsive after heavy load, fully restart the VM and smoke-check again:

```bash
PATH="/c/Program Files/Oracle/VirtualBox:$PATH" scripts/virtualbox-net.sh stop
PATH="/c/Program Files/Oracle/VirtualBox:$PATH" VBOX_NIC_TYPE=virtio scripts/virtualbox-net.sh start
scripts/virtualbox-net.sh smoke
```

---

# Build and Run

Build:

```bash
make
```

Run:

```bash
make run
```

Network ingress test:

```bash
make run-net-rx
```

In another terminal, run the protocol probe against the QEMU socket-netdev path:

```bash
make probe-net
```

QEMU HTTP host-forward smoke test:

```bash
# terminal 1: build the ISO and start QEMU with host TCP 8080 forwarded to guest port 80
make run-net-http
```

```bash
# terminal 2: run a bounded curl probe
make smoke-net-http
```

The host port is configurable:

```bash
HOST_HTTP_PORT=18080 make run-net-http
HOST_HTTP_PORT=18080 make smoke-net-http
```

The host-forward target uses Moonshot's static QEMU user-net address model:

```text
guest IPv4: 10.0.2.15
guest netmask: 255.255.255.0
QEMU user-net gateway/router: 10.0.2.2
guest HTTP port: 80
QEMU -netdev: user,id=net0,hostfwd=tcp::${HOST_HTTP_PORT}-10.0.2.15:80
```

DHCP parsing/client logic exists in the pure stack, but this QEMU host-forward harness bypasses DHCP and configures the guest address statically in the kernel. At virtio-net startup the guest emits a gratuitous ARP-style announcement for `10.0.2.15` so QEMU user networking can associate the static address with the guest MAC before hostfwd traffic arrives. `run-net-http` prints the exact `-netdev` argument, guest IPv4 address, host-forward target, curl command, QEMU pid, and serial log path. Serial output is captured under `build/net-http/serial.log` and tailed while QEMU runs.

A successful curl includes an HTTP 200 response from the resident web service:

```text
HTTP/1.1 200 OK
host=moonshot
path=/
```

Useful host-side targets:

```bash
make diagnose-net-http
make stop-net-http
make stop-qemu
```

`run-net-http` refuses to start if `HOST_HTTP_PORT` is already listening. It also stops recorded or matching stale Moonshot host-forward QEMU instances before launching a fresh one. `smoke-net-http` uses curl timeouts and, on failure, prints QEMU process state, host listener information from `ss -ltnp` or `lsof`, readiness markers found in the serial log, and the last serial log lines.

Common failure signatures:

* Port already in use: `run-net-http` reports the listener for `HOST_HTTP_PORT`; choose another port, for example `HOST_HTTP_PORT=18080`.
* Stale QEMU: `make diagnose-net-http` shows matching QEMU processes; `make stop-net-http` terminates them and removes the recorded pid.
* No RX activity: diagnostics report missing `virtio-net poll_rx isr_status`, `virtio-net TCP SYN received`, and request/response markers.
* No DHCP lease: the current host-forward path is static IPv4, not DHCP. The guest should log `virtio-net readiness: dhcp-disabled-static-ip`, `virtio-net readiness: ipv4-configured address 10.0.2.15`, and `virtio-net readiness: static-ip-announced`.
* No TCP SYN: look for missing `virtio-net TCP SYN received`; this usually points to hostfwd, port/listener trouble, or a mismatch between the kernel static address and the `hostfwd` target address.
* TCP accept failure: look for `virtio-net TCP accept failed` and the TCP slot dump.
* HTTP response failure: look for `EventPort delivered HTTP request event`, `HTTP network response TCP send`, and `virtio-net TCP HTTP response bridge`.

Metrics bridge:

```bash
make run-metrics
```

Observability quickstart:

```bash
# terminal 1: run QEMU with UDP socket networking
make run-net-rx
```

```bash
# terminal 2: poll Moonshot metrics frames and expose Prometheus text
make run-metrics
```

```bash
# terminal 3: start Prometheus and Grafana
docker compose -f docker-compose.grafana.yml up
```

```bash
# terminal 4: inject a delayed request through the metrics bridge forwarding port
scripts/send-virtio-net-frame.py --qemu-port 5557 --local-port 0 "GET http://demo/sleep"
```

Verify the bridge endpoint:

```bash
curl -s http://127.0.0.1:9109/metrics | grep -E 'moonshot_(http_ingress_accepted|invocations_accepted|responses_finished|writev_calls|delay_requests|invocations_suspended|invocations_resumed|lifecycle_rejects)_total'
```

Grafana is available at `http://127.0.0.1:3000` with `admin` / `admin`.
Open Dashboards, then `Moonshot / Moonshot Current Metrics`.

Tests:

```bash
make test
```

Serial output is wired to stdio.

---

# Current Network Milestone

Moonshot's current network path is intentionally small but can complete a single in-order HTTP request/response exchange over TCP:

```text
QEMU socket-netdev UDP frame
→ virtio-net RX
→ Ethernet dispatch
→ ARP / IPv4 / TCP endpoint
→ HTTP request event
→ resident initial_web_response service
→ response_finish
→ TCP payload frame
→ virtio-net TX
```

Confirmed behavior:

* ARP request for `10.0.2.15` returns an ARP reply from the Moonshot MAC.
* TCP SYN to `10.0.2.15:80` returns a valid SYN-ACK.
* Final ACK transitions the endpoint to `Established`.
* In-order HTTP GET payload is ACKed and delivered into the existing HTTP event path.
* The resident `initial_web_response` service emits a response containing `HTTP/1.1 200 OK`, `host=moonshot`, and `path=/`.
* The kernel sends that response as one TCP payload segment on the same connection.
* The probe validates IPv4/TCP checksums and ACKs the response payload.

Current deliberate limitations:

* one small in-order request payload
* one bounded response segment
* no retransmission
* no out-of-order queue
* no congestion control
* no FIN/close handling
* no DHCP/DNS/gateway routing in this path

---

# Repository Shape

```text
kernel/         freestanding kernel
user/           freestanding userspace services
shared/         ABI definitions shared by kernel and userspace
tests/          Catch2 hosted tests
scripts/        host-side tooling and metrics bridge
build/          build products
third_party/    Limine and external dependencies
```

---

# Current Status

Moonshot is still an experimental research project.

The architecture is evolving rapidly and no compatibility guarantees are made.

Current strengths:

* explicit authority
* simple execution model
* strong observability
* hosted testability
* small codebase
* modern C++ implementation

Current limitations:

* no strong isolation boundary
* no SMP scheduler
* no persistent storage subsystem
* no complete TCP/IP stack
* no capability persistence
* no security hardening
* no production readiness

The focus remains validating execution and ownership models before expanding system surface area.

---

# Core Concepts

## Capabilities

Programs do not receive unrestricted access to global kernel resources.

Instead, they execute inside a capability namespace containing only the authorities explicitly granted to them.

Conceptually:

```cpp
caps.log.info("hello");
caps.clock.now();
caps.storage.put(...);
```

Authority is explicit.

If a capability is not present, the operation cannot be performed.

Moonshot intentionally avoids ambient authority.

---

## Invocations

Moonshot is invocation-oriented.

Traditional systems typically attach authority to processes.

Moonshot attaches authority to invocations.

An invocation represents a specific causal chain:

```text
event
→ invocation
→ capability operations
→ completion events
→ response
```

Capabilities created during an invocation are associated with that invocation.

The kernel tracks:

* invocation creation
* suspension
* resumption
* completion

This allows causality to become a first-class concept rather than an observability convention.

---

## Event Ports

Services are activated by events.

Conceptually:

```text
network ingress
timer completion
future DNS completion
future Redis completion
future database completion
```

all become events delivered through typed kernel interfaces.

Events create invocations.

Invocations carry authority.

This model avoids traditional blocking execution and encourages explicit asynchronous workflows.

---

## Suspend and Resume

External work is expected to suspend execution rather than block it.

Conceptually:

```text
request
→ delay.after(1000)
→ invocation suspended
→ timer completion
→ invocation resumed
→ response
```

This mechanism is intended to generalize to:

* databases
* DNS
* outbound HTTP
* storage
* IPC

without exposing traditional blocking APIs.

---

## Typed Contexts

Moonshot prefers typed context objects over integer handles.

Instead of:

```c
int fd;
```

the preferred direction is:

```cpp
HttpRequestContext
InvocationContext
DelayCompletionContext
```

A context combines:

* authority
* lifecycle state
* event identity
* mapped data views

This makes invalid states difficult to express and eliminates many classes of handle confusion.

---

## Loaned Memory

One of the central ideas in Moonshot is loaned memory.

The kernel may map transport or request buffers directly into userspace as immutable borrowed views.

Benefits include:

* reduced copying
* zero-copy parsing
* explicit ownership boundaries
* prevention of accidental mutation

Applications are expected to copy data they wish to retain beyond the lifetime of the loan.

Moonshot already uses immutable request mappings for invocation data.

---

## Typed Kernel Interfaces

Moonshot intentionally avoids POSIX-style integer APIs.

Instead of:

```c
read(fd, buffer, length);
```

the target direction is closer to:

```cpp
expected<ReadonlyLoan<RequestBytes>, ReceiveError>
receive(StreamCapability&);
```

Ownership, authority, and lifetime semantics are carried by the types themselves.

The ABI strongly favors:

* typed authority
* explicit ownership
* bounded lifetimes
* impossible-to-confuse interfaces

---

## State Machines

Moonshot increasingly models lifecycle-oriented behavior as explicit state machines.

Examples include:

* response lifecycle
* invocation lifecycle
* event delivery lifecycle
* future TCP connection lifecycle

Optional Boost.Ext SML integration has been validated under:

```text
-ffreestanding
-fno-exceptions
-fno-rtti
-nostdlib
```

making compile-time declarative state machines a viable implementation tool.

State machines describe transitions.

They do not own resources, memory, I/O, or capabilities.

---

## Locality and Scheduling

Moonshot currently favors locality over aggressive balancing.

Modern multicore systems increasingly resemble small distributed systems sharing a motherboard:

* cache ownership matters
* memory locality matters
* lock contention matters
* cross-core coordination is expensive

The long-term direction favors:

* per-core locality
* explicit ownership transfer
* message passing
* minimizing synchronization

Early scheduling is intentionally simple.

The current model assumes cooperative suspension at capability boundaries with watchdog-based enforcement for pathological CPU consumers.

---

## Observability

Observability is considered a core system feature rather than an afterthought.

Moonshot currently exports metrics through a custom Ethernet protocol and host-side Prometheus bridge.

Metrics already include:

* ingress counts
* invocation counts
* suspend/resume counts
* response counts
* lifecycle violations

The long-term goal is for causality, ownership, and execution flow to be directly observable through the runtime model.

---

## Testing Philosophy

Moonshot attempts to keep hardware-facing code thin.

The majority of policy logic should compile and execute as normal hosted C++ wherever practical.

This includes:

* protocol parsers
* lifecycle management
* timer queues
* capability semantics
* ownership systems
* scheduling policy
* protocol state machines

Catch2 coverage is preferred for policy validation.

QEMU remains important for integration testing, but should not be the only validation strategy.

---

# Long-Term Direction

Moonshot is exploring whether a capability-oriented, invocation-driven execution model can provide:

* simpler reasoning
* stronger ownership guarantees
* better observability
* explicit causality
* improved locality
* reduced accidental complexity

without inheriting large portions of the traditional POSIX process and file descriptor model.

Whether those goals ultimately succeed remains an open question.

The project exists to find out.
