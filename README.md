# Moonshot OS Skeleton

A deliberately tiny x86_64 freestanding C++ operating system experiment.

Current capabilities:

* boots with Limine under QEMU
* prints to serial
* loads `hello.elf` as a Limine boot module
* parses enough ELF64 to find `PT_LOAD` segments
* maps and enters a userspace executable

This is not yet a capability OS. It is the first steel tooth: boot, map, jump.

The long-term direction is a capability-oriented asynchronous operating system with:

* typed kernel interfaces
* explicit authority transfer
* async-first execution
* ownership-aware memory semantics
* per-core locality
* modern C++ APIs instead of POSIX-era integer soup

---

## Expected tools

On Debian-ish hosts:

```bash
sudo apt install build-essential clang lld xorriso qemu-system-x86 mtools git
```

You also need Limine checked out into `third_party/limine`:

```bash
git clone https://github.com/limine-bootloader/limine.git third_party/limine
make -C third_party/limine
cp third_party/limine/limine.h kernel/limine.h
```

---

## Build and run

```bash
make iso
make run
```

Serial output is wired to stdio.

---

## Repository Shape

```text
kernel/       freestanding C++ kernel
user/         freestanding ELF module packaged into the boot ISO
build/        build products and ISO staging tree
third_party/  Limine checkout lives here
```

---

## Big Warning

The current userspace model is intentionally primitive.

Right now:

* there is no isolation
* there is no syscall layer
* there is no scheduler
* there is no userspace memory protection
* there is no process model worth bragging about
* there is absolutely no security boundary

The kernel currently does the minimum necessary to:

1. boot
2. establish memory management
3. map a userspace ELF loaded as a Limine module
4. transfer execution

First boot. Then dignity.

---

# Design Direction

Moonshot is exploring a capability-oriented execution model designed around explicit authority and ownership semantics instead of ambient process privilege.

The current direction intentionally avoids large portions of the traditional POSIX model:

* no ambient authority
* no untyped file descriptor soup
* no pointer + length syscall interfaces
* no assumption that shared mutable state is cheap
* no assumption that process boundaries are the primary abstraction

Instead, the system is being shaped around:

* typed capabilities
* capability namespaces
* explicit authority transfer
* async-first execution
* per-core locality
* message-oriented APIs
* bounded ownership and lifetime semantics
* zero-copy borrowed memory where possible

---

## Capabilities

Programs do not receive unrestricted access to global kernel resources.

Instead, they execute inside a capability namespace containing only the authorities explicitly granted to them.

Conceptually:

```cpp
caps::clock.now();
caps::log.info("hello");
caps::storage.put(...);
```

These are not ambient globals in the POSIX sense. They are process-local bindings to capability-backed objects.

Capabilities may internally resolve to different implementations using variant-based dispatch:

```cpp
using StorageCap = std::variant<
  InMemoryStore,
  PageStore,
  RemoteStore
>;
```

This allows the same program interface to operate against different execution environments without rewriting application code.

The long-term goal is for application code to depend on semantic capabilities rather than infrastructure details.

---

## Typed Kernel Interfaces

Kernel APIs are intended to expose typed ownership-aware objects rather than primitive integer handles and pointer/length pairs.

Instead of:

```c
read(fd, buf, len);
```

the target direction is closer to:

```cpp
expected<ReadonlyLoan<RequestBytes>, ReceiveError>
receive(StreamCapability&);
```

Lengths and ownership semantics are carried by the types themselves rather than manually synchronized by callers.

The ABI direction strongly favors:

* bounded lifetime-tracked objects
* explicit ownership transfer
* typed authority
* impossible-to-confuse interfaces

---

## Loaned Buffers

One of the central ideas under exploration is loaned memory.

The kernel may map request or transport buffers directly into a process as read-only borrowed objects:

* avoiding unnecessary copies
* enabling zero-copy parsing
* enforcing ownership boundaries
* preventing accidental mutation of kernel-owned memory

Applications are expected to explicitly copy data they intend to retain beyond the lifetime of a loan.

The long-term direction is for network and IPC paths to operate primarily on borrowed ownership-aware views rather than mutable shared buffers.

---

## Web-Oriented Capability Experiments

One of the most interesting directions currently under exploration is treating web requests as typed capabilities rather than raw socket byte streams.

Conceptually:

```cpp
auto id = request.params.require<UserId>("id");

return request.respond(
  Status::ok,
  Json{{"id", id}}
);
```

A `WebRequest` capability would expose:

* URI views
* typed route/query parameters
* header views
* content type information
* request body loans
* bounded response authority

rather than mutable parser state and arbitrary socket access.

The immediate implementation target is intentionally modest:

* HTTP/1.1
* keep-alive support
* strong observability
* capability-oriented routing

before exploring more advanced transport concerns.

---

## Locality and Scheduling

The scheduler direction currently favors locality over aggressive balancing.

Modern multicore systems increasingly behave like small distributed systems sharing a motherboard:

* cache ownership matters
* lock contention matters
* cross-core coordination is expensive
* memory locality matters

The long-term direction is therefore biased toward:

* per-core execution locality
* message passing over shared mutation
* explicit ownership transfer
* minimizing cross-core synchronization

The current belief is that preserving locality and ownership boundaries is often more important than aggressively redistributing work across cores.

---

## Testing Philosophy

The intention is for the majority of kernel policy and ownership logic to compile as normal hosted C++ wherever possible.

Hardware-facing code should remain thin.

The goal is for:

* allocators
* capability tables
* IPC semantics
* parsers
* ownership systems
* scheduling logic
* protocol machinery

to remain testable outside full-system emulation whenever practical.

QEMU integration tests are still expected, but should not be the only validation strategy.

---

## Current State

Moonshot is still extremely early.

The kernel can currently:

* boot
* establish memory management
* load and execute a simple userspace ELF
* experiment with capability-oriented execution concepts

Most of the difficult work remains ahead:

* isolation boundaries
* scheduling
* IPC semantics
* networking
* TLS
* capability lifecycle management
* observability
* userspace runtime design
* testing infrastructure
* storage systems

The current focus is validating foundational execution and ownership models before expanding system surface area.
