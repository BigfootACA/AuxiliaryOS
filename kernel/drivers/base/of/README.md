# OF blob backends

`of_tree` is opaque to callers. Its private operations implement topology,
phandle and compatible lookup, properties, names, inherited cell widths and
NUMA locality, and device slots. `OF_BACKEND_BLOB` uses the existing libfdt
walker. `OF_BACKEND_INDEX` retains the immutable blob and adds topology,
property-name intern keys, phandle and compatible indices, and device slots.
The main tree is indexed after memory initialization and before device scanning.
If index creation fails, boot warns with the error and uses the blob backend.
Blob device slots are optional under memory pressure; registry lookup remains
available. Both backends seed any slots with devices registered before MM init.

`of_tree_create()` borrows a validated blob; it never owns or modifies it.
Callers must keep both the blob and tree alive while using nodes, property
values, iterators or device slots. `of_tree_destroy()` frees only the backend.
Create/destroy and reader lifetimes are serialized by the owner; the registry
lock protects publication, not reader reclamation. Boot seeds existing device
slots before SMP. Runtime slot access uses the device registry lock, including
removal and multiple devices sharing one node.

The 24-byte legacy node fields and offset bridge remain only during the caller
migration. New operations and driver scan hot paths dispatch through the ops.
Unwrapped temporary blobs use the reference ops, so mutable boot handoff blobs
are never silently indexed. Step 3 must remove the legacy fields and bridges;
they are not a compatibility ABI. Runtime changesets and generation handling,
the unflattened backend, and RAM/cmdline policy belong to later steps.

Cell-width access keeps the existing inclusive ancestor lookup semantics.
Register decoding explicitly obtains the parent bus before reading its widths.
Numeric/property access keeps libfdt's negative errors; topology and phandle
parsing keep the existing positive errno convention.

The conformance selftest compares both implementations with libfdt on generated
trees and checks malformed properties and duplicate phandles. The benchmark
uses a full walk as its timing unit, checks scan and construction budgets, and
checks construction scaling from 2655 to 5310 nodes. libfdt build assumptions
remain unchanged.

The early `of.index_fail` boot option injects ENOMEM into main-tree index
creation once. Run `driver_selftest=of-boot` normally and with this option and
compare the sorted `boot device:` inventories (ID, DT path, driver and status).
The selftest also checks node/ID lookup against a registry snapshot, including
the root registered before backend initialization.
