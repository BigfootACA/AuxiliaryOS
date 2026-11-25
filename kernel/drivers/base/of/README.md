# OF blob backends

`of_tree` is opaque to callers. Its private operations implement topology,
phandle and compatible lookup, properties, names, inherited cell widths and
NUMA locality, and device slots. `OF_BACKEND_BLOB` reads properties through
libfdt and can index topology, phandles, cell widths and NUMA locality.
It falls back to the libfdt walker if this smaller index cannot be built.
`OF_BACKEND_INDEX` retains the immutable blob and adds topology,
property-name intern keys, phandle and compatible indices, and device slots.
`OF_BACKEND_UNFLATTENED` owns a graph of nodes and linked properties, interned
property names, copied names/values, and phandle/compatible lookup tables. Its
builder reuses a temporary validated index, then destroys the staging index;
unflattened operations read only their own node/property storage.

The main tree is selected after memory initialization, before device scanning.
At least 2 GiB of published RAM selects unflattened, otherwise index. The RAM
count includes available, heap and kernel physical-map regions, including RAM
already allocated by the kernel; firmware/reserved/MMIO regions do not count.
`of.backend=auto|blob|index|unflattened` overrides selection, and an invalid
value warns and uses the RAM policy. INFO logs the selected backend, reason,
RAM count, construction time and permanent allocation size.

Backend constructors register individually through initdata. Construction
failure warns with its errno and follows unflattened -> index -> blob. Only
failure of the final blob backend panics.
Blob device slots are optional under memory pressure; registry lookup remains
available. Both backends seed any slots with devices registered before MM init.

`of_tree_create()` borrows a validated blob; it never owns or modifies it.
Keep the blob immutable while a blob or index wrapper exists.
Callers must keep both the blob and tree alive while using nodes, property
values, iterators or device slots. `of_tree_destroy()` frees only the backend.
Create/destroy and reader lifetimes are serialized by the owner; the registry
lock protects publication, not reader reclamation. Boot seeds existing device
slots before SMP. Runtime slot access uses the device registry lock, including
removal and multiple devices sharing one node.

The 24-byte legacy node fields and offset bridges remain during backend delivery
(a) and the independently verified subsystem migrations (b). `of_parent_offset`,
`of_path_offset`, `of_subnode_offset`, `of_node_offset_by_compatible` and
`of_node_offset_by_phandle` are drop-in libfdt replacements that dispatch through
the selected backend. New operations and driver scan hot paths use the handle
API. Mutable boot handoff blobs (UEFI loader, packed native Image copies) keep
calling libfdt directly so they are never silently indexed. The final migration
commit (c) MUST delete the legacy fields and bridges; they are not a
compatibility ABI. Until then, unflattened trees also borrow the original blob
solely for legacy readers, so callers must retain that blob despite the owned
node/property storage.
Runtime changesets and generation handling belong to later steps.

Cell-width access keeps the existing inclusive ancestor lookup semantics.
Register decoding explicitly obtains the parent bus before reading its widths.
Numeric/property access keeps libfdt's negative errors; topology and phandle
parsing keep the existing positive errno convention.

The conformance selftest compares all three implementations with libfdt on
generated trees and checks malformed properties and duplicate phandles. It
verifies owned unflattened names/values and borrowed blob/index value pointers.
The benchmark uses a full walk as its timing unit, checks scan and construction
budgets for all three backends, and
checks construction scaling from 2655 to 5310 nodes. libfdt build assumptions
remain unchanged.

The early `of.unflattened_fail` and `of.index_fail` options inject ENOMEM once
into the respective default constructors. Unflattened injection runs after
partial allocations, exercising their cleanup before fallback. Explicit
fixture trees are unaffected. The KVM matrix verifies RAM selection, every
override, each fallback step and both failures together on SMP1/SMP4, comparing
sorted `boot device:` inventories (ID, DT path, driver and status). `of-boot`
also checks node/ID lookup against a registry snapshot, including the pre-MM
root. `of-policy` checks the exact 2 GiB boundary independently of reservations.
`of-unflattened` verifies owned names and values against changes in the source
buffer. All tests are explicit cmdline runners.
