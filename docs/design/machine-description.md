# Machine descriptions

Design date: 2026-11-29. Source baseline: `0600aa64b` (`feature/sm8750`).
Status: design for review by two non-author model families; implementation
starts only after this document is final. Revision 3 answered review round 1
(appendix A); revision 4 answered round 2 (appendix B); revision 5 adds the
boot-only kind and the `serial-port` row that the UART gamepad design needs
(appendix C); revision 6 replaces that row with described serdev children
(appendix D); revision 7 answered the review of revision 6 (appendix E); revision 8 follows
the device model of the dependent design (appendix F). The
SMBIOS-only
mechanism it generalises is described in section 3. Rotation, its first
`devices` consumer, depends on `feature/display-output-rotation` (section 7).

## 1. Purpose and decisions

A machine description is AuxiliaryOS's own record of facts about one machine
that the device tree (DT) handed over by firmware does not state. One data file
describes one machine. Code stays generic: everything specific to a machine
lives in its data file, never in code, tables or commit messages.

Decisions:

- **The live FDT is never modified.** No copy, merge, overlay or write.
  Matching and reference resolution only read it. Drivers, `sysfs` and firmware
  tables see the DT exactly as firmware gave it.
- **A description is a separate tree** with its own storage and lookup API. It
  relates to hardware only by *reference*: an entry may name the live DT node it
  is about, but its content is never written into that node.
- **A description only fills gaps.** A value from a description is used only
  when the live DT does not state it (section 7). It never overrides the DT.
- **SMBIOS is one consumer, not the owner.** The existing SMBIOS description
  becomes the `smbios` section of a general description.
- **One fixed precedence for every value** (section 7). Consumers do not choose
  their own order.
- **Narrow scope** (section 2). A description supplies facts; it is not a place
  for tuning, limits or driver behaviour.

## 2. Scope

### 2.1 What belongs here

Facts about how a machine is built that its DT does not state, and that a
generic consumer can act on without machine-specific code. Examples:

- how a panel is mounted (its rotation), when the vendor DT does not say;
- what a button or control is for, when the DT only names a GPIO or key code;
- where several displays sit relative to each other.

### 2.2 What does not belong here

- Voltages, currents, clock rates, regulator or thermal limits, timing values.
- Driver quirk switches, workarounds, feature flags, or any value whose purpose
  is to select a driver code path or firmware variant.
- Anything that changes how a driver programs hardware: if a DT is read wrongly,
  fix the reader in code; if a rule is general, make it a generic rule. A DT is
  only changed when there is no other way.
- Per-user preferences: those belong in confd (user settings).
- A value that only "this machine" would choose. Every registered `devices`
  property must pass three tests before section 8 lists it:
  1. a DT binding defines it for that class of node, so it is something the
     machine's DT could have said itself (panel-common `rotation` is);
  2. its consumer is generic code that behaves the same on every machine and
     has no branch on machine identity;
  3. it records how the hardware is built, not a choice between behaviours.

  Description files are per machine by design and may be named after the
  product; the rule against machine names applies to code, tables and commit
  messages, not to data. What keeps the files from turning into a quirk table
  is the registry: a file can only state facts of the kinds listed in
  section 8.
- Secrets, keys, serial numbers or other per-unit data (SMBIOS fills those from
  the system at runtime, as today).

### 2.3 Ownership and registration

Each section and property is owned by the consumer subsystem that reads it,
which defines its meaning. Section 8 is the central registry: every section and
property is listed there, with owner, units, precedence and runtime-replacement
behaviour, before code reads it. The core validates structure (section 5); a
property missing from the registry is reported at INFO level at load and not
served to consumers.

## 3. Current state

- Data: `data/smbios/*.dts` (with `soc/*.dtsi`), compiled with `dtc` and
  packed 8-byte aligned into `$(O)/data/smbios/embedded.bin`, linked into the
  kernel by `kernel/firmware/tables/smbios-embedded.S`
  (`kernel/firmware/tables/Makefile`).
- Format: root `compatible = "auxiliaryos,smbios-machine"`; `match-*` nodes;
  optional `fallback`; an `smbios` node of tables.
- Selection: `smbios_dt_match()` / `smbios_dt_select()` in
  `kernel/firmware/tables/smbios-dt.c`. A `match-*` node fits when every
  property equals the live root's property; for `compatible`, every listed
  string must appear in the live root's `compatible`, ranked by its index. A
  non-fallback match wins at once; otherwise the best-ranked fallback. The
  result is only the chosen blob, not which `match-*` node fitted. A
  description with no `match-*` node counts as a non-fallback match.
- Sources (`smbios-source.c`): `smbios_dtb=<path>` on the command line, then the
  embedded set; at runtime the `/kernel/firmware/smbios` bus object offers
  `Load` (path or URL), `LoadSnapshot` (caller file descriptor), `Clear`,
  `Show`, `Snapshot` and the `Info`, `Table`, `Capabilities` properties.
- Permissions: `kobject-bus` methods check only `uid == 0` against the mode's
  execute bit (`kernel/ipc/kobject-bus.c`); a refused call never reaches its
  handler.
- Use: only SMBIOS generation, at `firmware_tables_init()`.

## 4. File format and resolution

```dts
/dts-v1/;
/ {
	compatible = "auxiliaryos,machine-description";
	/* Optional: a fallback description loses to any exact match. */
	fallback;

	match-vendor   { model = "..."; qcom,board-id = <...>; };
	match-mainline { compatible = "vendor,board"; };

	smbios { ... };                 /* SMBIOS schema, restricted (section 8) */

	machine { };                    /* whole-machine facts; none registered yet */

	devices {                       /* facts about one piece of hardware */
		top-panel {
			match = "match-vendor";
			target-compatible = "vendor,panel-model";
			rotation = <270>;
		};
	};
};
```

### 4.1 Structure

- `compatible` is `"auxiliaryos,machine-description"`. The old
  `"auxiliaryos,smbios-machine"` stays accepted and means a description with
  only `match-*`, `fallback` and `smbios`.
- `match-*` and `fallback` keep today's fitting semantics.
- **Every description must have at least one `match-*` node or `fallback`.**
  A description with neither would match every machine and shadow the others;
  it is rejected (embedded ones at build time, others at load).
- Sections are optional. Unregistered properties are reported and not served.
- `devices/<name>` entries name their target with exactly one of:
  - **`target-compatible` (preferred)**, which requires `match`;
  - **`target-path`**, allowed only when the target cannot be named by
    compatible: the node has no `compatible`, or **no string of its compatible
    list** is carried by that node alone among the candidate nodes (enabled,
    non-root; section 4.2). This uses the same string set and candidate set as
    `target-compatible` resolution, so a node that a later string names
    uniquely must use `target-compatible`. Resolution checks this and rejects
    a `target-path` entry whose target could be named by compatible.
  - Labels from the live DT's `__symbols__` are deliberately not supported:
    they are optional, change when firmware is rebuilt, and would add a third
    resolution path.
- `match` names a `match-*` node of the same description. A description has
  at most 8 `match-*` nodes (section 5.1), so the selection result can record
  every fitted node.
- Property names and units follow the DT binding they stand in for (for
  example `rotation` counts counter-clockwise like panel-common).
- **Described children.** A `devices/<name>` entry may carry a container node,
  `serdev-children`, whose subnodes describe devices wired under the target
  the way a DT would place them as children (section 4.4).

### 4.2 Resolution order

Resolution runs once when a description becomes active, in this order:

1. **Validate** the whole description (section 5.1). Only these structural and
   schema checks can reject the whole description (section 4.3).
2. **Fit** every `match-*` node against the live root and record the set of
   fitted names (section 6.1).
3. **Gate** `devices` entries: an entry whose `match` names a node that did not
   fit is *inactive*. Inactive entries are listed in `Info` but take part in no
   further check, so mutually exclusive vendor and mainline entries never
   collide.
4. **Resolve** each active entry against candidate nodes: enabled nodes only
   (`status` absent, `"okay"` or `"ok"`), never the root node.
   - `target-compatible`: every candidate whose `compatible` list contains the
     string.
   - `target-path`: the node at that path, if it is a candidate.
   - Exactly one candidate: the entry is *resolved*. Zero or more than one: the
     entry is *rejected* with the reason recorded in `Info`. Other entries and
     sections are still used.
5. **Duplicates**: when two resolved entries name the same node and both state
   the same property, both entries are rejected for that property and the
   conflict is recorded. Each property is decided separately.

A rejected or inactive entry never applies, even partly.

### 4.3 Failure classes

There are exactly two, and each failure belongs to one:

- **Structural or schema failures** (section 5.1 only): the description is
  rejected as a whole, nothing of it applies, and selection moves on
  (section 6.1).
- **Resolution failures** (steps 3 to 5 above, and shadowing in section 7): an
  entry or a single property is marked inactive, rejected or shadowed with its
  reason in `Info`. Every other entry and section, including `smbios`, still
  applies. A panel entry that resolves to zero nodes therefore never stops the
  SMBIOS tables of the same description.

### 4.4 Described children

A described child is a node written as it would be written under the target in
a DT. It lives only in the description tree; it is never added to the live
FDT (section 1).

- **Containers.** A `devices/<name>` entry may hold one container per bus.
  The bus is an enum, `MACHINE_DESCRIPTION_BUS_SERDEV`, and its container is
  named `serdev-children`. Any other container name is unregistered and
  rejects the entry. A `serdev-children` container holds at most one child,
  because a serdev controller has one client.
- **Only listed properties.**
  - A described child has a `compatible`, which must be one the registry row
    allows (section 8).
  - Besides it, the child may hold only the properties the row lists for that
    compatible. For `auxiliaryos,uart-gamepad-mcu` these are `max-speed` and
    `power-node` (docs/design/uart-gamepad-mcu.md §4.0).
  - Any other property, or any subnode, makes the entry a resolution failure.
  - The list is closed, so a property that a DT would write as a phandle, or
    that needs the DT parent (`pinctrl-*`, `interrupts`, `reg`, `clocks`,
    `*-supply`, `*-gpios`), can never appear.
- **No phandles outside `smbios`.** A `phandle` or `linux,phandle` property in
  any section but `smbios` is a structural failure (section 5.1).
  - The SMBIOS schema keeps its own phandle references between tables
    (include/dt-bindings/firmware/smbios.md). Inside `smbios`, only the
    `/smbios/table@N` nodes may carry a phandle, so an SMBIOS reference can
    only name a table of the same description: never a described child, a
    `devices` entry or a live node. Those table nodes are never targets or
    children.
  - A described child carries only its closed property list, which holds no
    phandle-valued property. So no `of_*` call on it finds a phandle to
    resolve, and no description phandle can be mistaken for a live node.
- **References.**
  - References to live nodes are path properties named `*-node`, resolved
    against the live DT at activation.
  - Each must name an enabled node; an unresolvable one rejects the entry.
  - The registry row can add checks on the named node, run at activation. For
    `power-node`, the node must have exactly the pinctrl states `default` and
    `sleep`, and no registered driver may match it.
  - The result is cached as a live `of_node`.
- **How a child becomes a device.** The device core's DT scan
  (`scan_driver()`) visits a node's described children right after its live
  children, with the same parent device, and creates their devices as it does
  for live nodes. No other code creates them. Drivers then use the bus's usual
  client lookup; for serdev that is `serdev_device_get()`, which finds the
  controller through the parent device.
- **Same behaviour as a live child.** Every `of_*` call works inside the tree
  of the node it is given. Because of the rules above, a described child gives
  the same result as a live DT child with the same properties:
  - `of_read_*`, `of_is_compatible`, `of_is_enabled` and `of_get_name` read the
    child's own properties.
  - Calls that need `reg`, `interrupts`, `ports`, `clocks` or a phandle find
    no such property, and return what they return on a live child without it.
  - No call is special-cased.
  - `of_get_path` returns the description path, which is used only for
    diagnostics.
- **Precedence.**
  - If the target has live DT children of the same bus, the live DT already
    states the wiring. The described children are shadowed (section 7).
  - Legacy heuristics in drivers yield to described children. The consumer
    defines that per bus; for serdev see docs/design/uart-gamepad-mcu.md §4.4.
- **Outcome.** The consumer reports each child's outcome with
  `machine_description_child_status()`. The outcomes are:
  - for serdev, `bound`, `shadowed`, `deferred`, `failed` and `tty`;
  - for every bus, `rejected`, which the core itself records.

  They are listed in `Info.consumers`.
- **Described supplies.** A `devices/<name>` entry may also name, by path in a
  `<supply>-supply-node` property, the regulator a target's binding would
  reference; see docs/design/described-supplies.md.
- **Lifetime.** Described children are boot-only (section 6.3). They come only
  from the embedded set, so their handles stay valid until shutdown, and no
  reference is taken.

## 5. Validation and security

### 5.1 Validation

These are the structural and schema checks (section 4.3). A description is
rejected as a whole, never partly applied, when any of these fails:

- the blob is a valid FDT with one of the two root compatibles;
- size at most 64 KiB, node depth at most 4, at most 64 `devices` entries;
- property values at most 256 bytes; strings NUL-terminated, at most 255 bytes;
- at least one `match-*` node or `fallback`, and at most 8 `match-*` nodes
  (section 4.1);
- every `devices` entry has exactly one target property, and `match` where
  required, naming an existing `match-*` node (whether the target then resolves
  is a resolution question, not a structural one);
- the `smbios` section passes the SMBIOS schema and its type allowlist
  (section 8).
- no node outside the `smbios` section carries a `phandle` or
  `linux,phandle` property, and inside it only `/smbios/table@N` nodes do
  (section 4.4);
- the `smbios` section passes the SMBIOS binding's own checks, including its
  numeric `status` field, instead of the string rules above. The section name
  alone decides which rules apply, never the content.

Embedded descriptions are validated by the same checker at build time; a
failing file fails the build.
- The build-time tool runs the kernel's own structural checks.
- It also runs the SMBIOS builder on the `smbios` section, against a root that
  the first `match-*` node fits and a baseline generated from one CPU and one
  memory range. So `fill-from-system` fields resolve at build time; their real
  values come from the running system.

### 5.2 Privilege and audit

Today `kobject-bus` checks only `uid == 0` against a method's mode and answers
a refused call with `EACCES` before any handler runs, and `ipcbus_kcall`
carries uid, gid, pid and tgid but no capabilities. Neither a capability check
nor an audit record of a refusal is possible in the handler. The bus therefore
gains two generic features, used first by this object:

- **Credentials with capabilities.** When a call is queued, ipcbus records the
  caller's effective capability set next to uid and gid, from the calling task
  at that moment; `ipcbus_kcall_creds()` gains a capability output. A handler
  never looks the caller up by pid afterwards, so pid reuse cannot change the
  answer.
- **Method requirements and audit in the dispatcher.** A `kobject_bus` method
  may declare a required capability mask and an `audited` flag. The dispatcher
  checks mode, uid and the capability mask; for an audited method it writes one
  record for every call, allowed or refused, with caller uid, pid and
  capabilities, method, the request's source argument, the result and, after
  an allowed call, the new generation.

The machine object's `Load` and `Clear` declare root plus the existing
`NS_CAP_SYS_ADMIN` and `audited`. No new capability is introduced.

### 5.3 Sources and their trust

Path and mount state are not a security boundary: a read-only mount can be
remounted writable and a URL only names where bytes come from. This design does
not pretend otherwise. Its boundary is:

- **who may load**: root with `NS_CAP_SYS_ADMIN` (section 5.2), a caller that
  can already change every user setting, mount file systems and replace
  userspace;
- **what a description can do**: only state the facts registered in
  section 8, which by section 2.2 cannot select driver behaviour or firmware.
  A registered property that changes hardware state (described supplies,
  docs/design/described-supplies.md §3.5) is honoured only from the embedded
  set. A wrong description can at worst mislabel SMBIOS strings or set a panel
  rotation, both of which such a caller can already do through confd and the
  SMBIOS object. A property whose wrong value would matter for security may not
  be registered at all; if one is ever needed, signed or hash-pinned sources
  come first, in their own review;
- **what is checked**: every source is read once into kernel memory, opened
  with `FILE_NOFOLLOW` and as a regular file only, and the in-memory copy is
  what is validated and published, so the file cannot change between check
  and use.

Sources:

- **No bootloader-supplied descriptions** through `/chosen` or a similar boot
  parameter: their integrity would depend on every bootloader. Adding one
  requires its own review.
- **`machine_dtb=`** (alias `smbios_dtb=`) has the trust of the kernel command
  line it comes from, which a verified boot chain covers as part of the boot
  image. It is read only at boot (section 6.2).
- **Runtime `Load`** takes a path or URL from the privileged caller.
- **Every entry point goes through the machine core**, including the old SMBIOS
  object's `Load` and `Clear` and `smbios_description_load()`.
- **`LoadSnapshot` is removed**: it takes a caller file descriptor whose origin
  the audit record cannot name. `Snapshot` (read-only) stays.

## 6. Selection, sources and lifecycle

### 6.1 Selection

Selection keeps today's fitting rules but returns a result:

```c
struct machine_description_selection {
	const void *blob;          /* chosen description, NULL when none */
	int rank;                  /* best compatible index, as today */
	bool fallback;
	const char *fitted[8];     /* fitted match-* names; at most 8 (5.1) */
	size_t fitted_count;
};
```

The old `smbios_dt_select()` stays as a wrapper with its old result. Among
candidates the highest-priority *valid* one wins: a candidate that fits but has
a structural or schema failure (section 4.3) is rejected, recorded in `Info`,
and selection continues with the next candidate; it is never silently treated
as a non-match. Resolution failures never reject a candidate.

### 6.2 Sources and timing

Sources, from highest priority; the first valid source wins:

1. a runtime `Load` (section 6.3);
2. `machine_dtb=<path>` (alias `smbios_dtb=`);
3. the embedded set (`data/machine/*.dts` packed into the kernel).

- **Before driver probe only the embedded set is available.** It is selected in
  the firmware table setup, needs no file system and has no ordering race, so
  DT-bound consumers see it at bind time.
- **`machine_dtb=` is a late source.** It is read once the file system holding
  it is mounted, and then replaces the embedded description exactly like a
  runtime `Load` (section 6.3), with the same re-apply rules (section 8). It
  does not promise anything at probe time; a machine that needs a value at
  probe must carry it in the embedded set.

### 6.3 Runtime replacement

Consumers are of two kinds, fixed per property in section 8:

- **Atomic outputs** are built from the description alone and can be prepared
  in advance: today the SMBIOS tables.
- **Eventual consumers** apply the description to live hardware state, which
  can fail per target and cannot be prepared in advance: today panel rotation,
  per output.
- **Boot-only facts** decide how a device is bound before driver probe and
  cannot be changed safely while the system runs: today the serial port of a
  device that the DT does not place under its UART, as a described serdev
  child (section 4.4).
  - Their value is read once, from the embedded description, before driver
    probe.
  - `Load`, `Clear` and a late `machine_dtb=` never change a boot-only value:
    the transaction still runs for the other properties, and `Info` lists the
    boot-only change as ignored until the next boot.
  - Because they come only from the embedded set, which is part of the kernel
    image, their trust is the kernel's own (section 5.3).

`Load` and `Clear` run one transaction:

1. read, validate and select (sections 5 and 6.1);
2. resolve references (section 4.2);
3. **prebuild every atomic output**;
4. if any step fails, keep the old state entirely and return the error;
5. otherwise publish under one lock: the new description, its resolution and
   the prebuilt outputs together, and bump the **description generation** by
   one, only if the content differs from the active one;
6. after publishing, queue the listeners of eventual consumers (section 9) and
   send `Replaced` (section 10).

`Load` returns success once step 5 has published, with the new generation. It
does not wait for eventual consumers. Each eventual consumer reports, in
`Info.consumers`, the generation it has applied and, per target, the last
failure if any (for rotation: per output, with its device name). A caller that
needs the hardware to follow waits until every consumer reports the returned
generation, or reads the failures.

- `Clear` returns to the **embedded selection**, the baseline, or to none when
  no embedded description fits. A `machine_dtb=` description is not restored by
  `Clear`; it is only read at boot.
- A notification failure does not roll back a published replacement. The
  `Generation` property is authoritative; a listener that missed a
  notification sees a newer generation at its next read.

### 6.4 Storage

The active description is a private, validated FDT blob with its resolution and
its description generation. Lookups hold a reference, so a replacement never
frees a blob in use.

Two generations are kept apart everywhere they are shown:

- the **description generation**, owned by the machine core, bumped only by a
  real change of the active description;
- the existing **firmware table generation**, the global counter of
  `firmware_table_generation()`, bumped by any firmware table.

The SMBIOS object's `Info` reports both as `descriptionGeneration` and
`tableGeneration`, and `Snapshot` carries both, so a tool can tell whether the
description or only another table changed.

## 7. Precedence

One order applies to every value a description can supply (first wins):

1. **User setting** in confd, when the consumer registers one;
2. **Live DT** property;
3. **Machine description** (`machine` or `devices/*`);
4. **Kernel default**.

A description entry for a property the live DT already states is *shadowed*:
it is not used and `Info` lists it, so a stale description cannot override a
correct DT.

Rotation, the first `devices` consumer, follows this exactly. It depends on
the output rotation series on `feature/display-output-rotation`, which is not
in the `0600aa64b` baseline. That series gives the display core:

- an output rotation, taken at bind from the panel's DT `rotation`
  (counter-clockwise, converted to the core's clockwise turn);
- a user setting `/display/rotation/<output device>`, with `/` in the device
  name written as `-`, read through a per-output kconf watcher that starts when
  the output is added and is removed with it;
- no dependency on confd at probe: the watcher retries every second until
  confd is up, and reads the setting again every five quiet polls in case a
  change notification was lost. Until a setting arrives the output uses the
  value below, so no timeout or fallback is needed: a late setting turns the
  output when it arrives.

This design adds one step to its bind-time value: the panel node's DT
`rotation`, otherwise the resolved description entry's `rotation`, otherwise 0.
The user setting, when present, wins over both and re-applies at once; when
deleted the output returns to that value. The display core is the single owner;
the description is a source it reads, never a second policy.

## 8. Registry of consumers and properties

| Section / property | Owner | Units and semantics | Precedence | Kind (6.3) | After runtime replacement |
|---|---|---|---|---|---|
| `smbios`, standard types | firmware tables | `include/dt-bindings/firmware/smbios.h`, named form | description > generated baseline | atomic | regenerated in the same transaction |
| `devices/*` `rotation` | display core | degrees, counter-clockwise, panel-common binding | section 7, user setting `/display/rotation/<device>` | eventual, per output | re-applied to outputs without a user setting; applied generation and per-output failure in `Info.consumers` |
| `devices/*` `serdev-children/*` | serdev core | Children of the target UART, as `bindings/serial/serial.yaml` places serdev children, with `serial-peripheral-props` and the child's own binding. At most one child. Allowed: `auxiliaryos,uart-gamepad-mcu` with `max-speed` (optional) and `power-node` (required; exactly `default` and `sleep` pinctrl states, no driver matches it). A `*-node` reference stands in for the phandle the binding would use. | Live DT children > described children > driver legacy heuristics (4.4); outcomes in `Info.consumers` | boot-only | ignored until the next boot, listed in `Info` (docs/design/uart-gamepad-mcu.md §4) |
| `devices/*` `<supply>-supply-node` | regulator core | Path of the live regulator node that the target binding's `<supply>-supply` would reference, admitted per `(consumer binding, supply)` with provider rules (embedded set only; class, LDO only, range, exclusive, no parent supply, not always-on). Admitted: `qcom,hall-switch` / `vdd`. docs/design/described-supplies.md §3 | Live `<supply>-supply` > described supply; outcome in `Info.supplies` | boot-only, embedded set only | ignored until the next boot |
| `devices/*` `width-mm`, `height-mm` | display core | mm of the panel's active area in its native orientation, panel-common binding. One unit: both or neither, one cell each; a duplicate on either name withholds both, with the reason in `Info`. Each 1 to 4000, checked by the consumer (`display_panel_common_size()`). docs/design/described-panel-size.md §3 | Live size in the reader's own binding > whole live panel-common pair > described pair; half a live size shadows | boot-only | ignored until the panel registers again |

SMBIOS restrictions: only standard informational types in their named form are
allowed. Raw data and OEM types 128 to 255 are rejected, because consumers such
as WiFi board-file selection read OEM strings to choose a firmware variant,
which section 2.2 excludes. An OEM type can only be added with a registry row
naming its consumer and passing review.

`machine` has no registered property yet. A display's desktop type is per
display (`docs/design/form-factor.md`), so if a description ever supplies it,
it is a `devices` entry targeting that display's panel and only a default under
the user's choice, never a machine-wide value.

A described-children row names the compatibles it allows and, for each, the
closed list of properties it may carry. Adding one is a
registry change reviewed like a new property: its binding must be in the tree,
and its driver must be generic. Otherwise a description could pick any driver.

A new consumer or property is added to this table, with its binding, owner,
precedence, kind and replacement behaviour, in the same change that first reads
it, and only after passing the three tests of section 2.2.

## 9. Kernel API

`include/kernel/firmware/machine-description.h` (names illustrative):

```c
/* Reference to the active description; NULL when none. */
struct machine_description *machine_description_get(void);
void machine_description_put(struct machine_description *desc);
uint64_t machine_description_generation(const struct machine_description *desc);

/*
 * Registered properties of a description the caller holds a reference to.
 * Returned pointers point into that description and are valid only until the
 * caller's machine_description_put() of it.
 */
int machine_description_read(const struct machine_description *desc,
	const char *section, const char *property, const void **value, int *len);
int machine_description_node_read(const struct machine_description *desc,
	const of_node *node, const char *property, const void **value, int *len);

/*
 * Copying helpers: each takes its own reference with machine_description_get(),
 * copies the value out, drops the reference and returns no pointer. *generation
 * (optional) reports the description the value came from.
 */
int machine_description_node_read_u32(const of_node *node,
	const char *property, uint32_t *value, uint64_t *generation);
int machine_description_node_read_string(const of_node *node,
	const char *property, char *buffer, size_t size, uint64_t *generation);

enum machine_description_bus { MACHINE_DESCRIPTION_BUS_SERDEV };

/*
 * Described children of a live node on one bus (section 4.4), from the
 * boot-only set. Fills up to max handles into the description tree (max may
 * be 0 to count) and returns the count; handles stay valid until shutdown.
 * Shadowed and rejected children are not returned.
 */
int machine_description_children(const of_node *parent,
	enum machine_description_bus bus, of_node *children, int max);
/* True when node is a handle into a description tree, not the live DT. */
bool machine_description_is_described(const of_node *node);
/*
 * The live node that a described node names in its *-node property:
 * 0 and *live set; ENOENT when the property is absent; EINVAL when node is
 * not described. Path resolution happened at activation; this only returns
 * the cached result.
 */
int machine_description_ref(const of_node *node, const char *property,
	of_node *live);
/* A consumer reports what became of a described child (section 4.4). */
void machine_description_child_status(const of_node *child,
	const char *status);

/* Replacement listeners of eventual consumers. */
struct machine_description_listener {
	void (*replaced)(struct machine_description_listener *listener,
		struct machine_description *active);
	void *context;
	/* private: state, list linkage */
};
int machine_description_subscribe(struct machine_description_listener *listener);
void machine_description_unsubscribe(struct machine_description_listener *listener);
/* An eventual consumer reports what it has applied (section 6.3). */
void machine_description_applied(struct machine_description_listener *listener,
	uint64_t generation, const char *target, int result);
```

- Every pointer comes from a description the caller holds; the only functions
  that take a reference themselves are `machine_description_get()` and the
  copying helpers, which never return pointers.
- `machine_description_node_read()` compares the node with the entries resolved
  at activation; it never searches the live tree again. A shadowed or rejected
  property returns `ENOENT`.
- Listener callbacks run one at a time on a dedicated kernel worker, in task
  context, after publication. `active` holds a reference for the duration of
  the call; a listener that keeps it takes its own.

Each listener has one state, changed only under the core's listener lock:

| State | Meaning | On a publication | On unsubscribe |
|---|---|---|---|
| `idle` | nothing to do | becomes `queued` | removed at once |
| `queued` | waiting for the worker | stays `queued`; it will see the newest description | taken off the queue and removed at once; never called |
| `running` | callback in progress | becomes `running+pending` | waits for the callback to return, then removed; the pending run is dropped |
| `running+pending` | another publication arrived during the callback | stays | as `running` |

After a callback returns, a `running+pending` listener becomes `queued` again
and is called with the newest description, never a stale one. After
`machine_description_unsubscribe()` returns, the worker holds no pointer to the
listener and never calls it again, so the listener may be freed. Callbacks must
not unsubscribe themselves.

## 10. Bus interface

A new object `/kernel/firmware/machine`, following the ipcbus rules
(properties are state, methods are actions, channels are events):

- Properties: `Info` (file, fitted `match-*` names, inactive, rejected and
  shadowed entries with reasons, and `consumers`: per eventual consumer the
  applied generation and per-target failures), `Generation` (the description
  generation), `Source`, `Machine` (the `machine` section), `Devices` (each
  resolved entry with its node and properties).
- Methods: `Load` (returns the published generation), `Clear` (privileged and
  audited in the dispatcher, section 5.2), `Show`.
- Channel: `Replaced`, sent after publication with the new generation; a send
  failure is logged and does not affect the published state.
- `/kernel/firmware/smbios` keeps `Info` (now with `descriptionGeneration` and
  `tableGeneration`), `Table`, `Capabilities`, `Show` and `Snapshot` (carrying
  both generations); its `Load` and `Clear` forward to the machine object;
  `LoadSnapshot` is removed (section 5.3).

## 11. Migration and compatibility

1. Move `data/smbios/` to `data/machine/` and the build rules to a description
   core (`kernel/firmware/machine/`), keeping the `embedded.bin` packing and
   adding the build-time validator.
2. Move matching and selection out of `smbios-dt.c` behind the selection result
   of section 6.1; keep the old wrapper.
3. Accept both root compatibles; existing files keep working unchanged (they
   already carry `match-*` nodes).
4. `smbios_dtb=` stays an alias of `machine_dtb=`, including paths to files
   built from the old `data/smbios/` location, subject to section 5.3.
5. Add capability credentials and dispatcher requirements and audit to ipcbus
   and `kobject-bus` (section 5.2), with their own tests.
6. Route the SMBIOS object's `Load` and `Clear` through the core; open sources
   with `FILE_NOFOLLOW`; remove `LoadSnapshot`; report both generations.
7. Add the API, bus object, registry checks and, once
   `feature/display-output-rotation` has landed, the rotation consumer.
8. Add a description for the first machine that needs one.

## 12. Tests

Named assertions, run in QEMU (`driver_selftest=` fixtures and a `virt` boot
with an embedded test description):

- Selection: exact versus fallback, rank, old and new root compatibles; the
  fitted-names result; a description without `match-*` or `fallback`, and one
  with 9 `match-*` nodes, rejected; a fitting description with a structural
  failure rejected and the next candidate selected; one with only resolution
  failures selected.
- Validation: each limit of section 5.1 rejects the whole description; an
  unregistered property reported and not served; SMBIOS raw and OEM types
  rejected.
- Resolution: `target-compatible` with `match` resolves; an entry gated by a
  match that did not fit is inactive and does not collide with its counterpart;
  a disabled node with the same compatible is not a candidate; the root is
  never a candidate; two candidates and zero candidates reject the entry while
  the rest, including `smbios`, applies; `target-path` to a node whose first
  compatible is shared but whose second is unique is rejected; `target-path`
  to a node with no unique string is accepted; duplicate properties reject both
  entries for that property.
- Precedence: a user setting overrides both; a DT property shadows a
  description entry, which `Info` lists; a description entry fills a missing DT
  property; the default applies when neither states it.
- Privilege and audit: a non-root call and a root call without
  `NS_CAP_SYS_ADMIN` are refused in the dispatcher and both leave an audit
  record, as does an allowed call; the capability is the one recorded when the
  call was queued.
- Runtime replacement: a symlink path is refused (`FILE_NOFOLLOW`); a file
  changed after it was read does not change what was published; the
  `LoadSnapshot` method no longer exists; a failure in SMBIOS prebuild keeps
  the old description and tables; the description generation bumps once per
  real change and not for an identical load, while `tableGeneration` may move
  on its own; `Snapshot` carries both; `Clear` returns to the embedded
  selection even after a `machine_dtb=` boot; concurrent `Load` and `Clear`
  serialise.
- Eventual consumers: `Load` returns before they apply; `Info.consumers` shows
  the applied generation per consumer and a failing output's error while the
  other outputs apply.
- Listeners: one call per publication; bursts coalesce to the newest; a
  `queued` listener unsubscribed is never called; unsubscribe during a callback
  waits for it and drops the pending run; a returned pointer stays valid until
  put; copying helpers return the generation they read.
- `machine_dtb=` is applied after mount as a replacement, and eventual
  consumers re-apply.
- Rotation end to end: description entry applies at bind with confd not yet
  up; a confd setting arriving later overrides it and re-applies; deleting the
  setting returns to it.
- Described children:
  - a UART with only described children returns them, and becomes a serdev
    controller (serdev core);
  - live DT children shadow them;
  - an unlisted property, a subnode, a disallowed compatible, an unknown
    container name and an unresolvable `*-node` each reject the entry;
  - a `phandle` outside `smbios` rejects the description, and `smbios`
    phandle references stay valid;
  - a second child in `serdev-children`, and a `power-node` with other
    pinctrl states or a matching driver, each reject the entry;
  - `scan_driver()` creates exactly one device for a described child, under
    its target's device, and none when live children shadow it;
  - each `of_*` call gives the same result on a described child as on a live
    child with the same properties, and a phandle lookup finds nothing;
  - `machine_description_ref()` returns the live node, `ENOENT` for an absent
    property and `EINVAL` for a live node;
  - every status reported with `machine_description_child_status()` appears
    in `Info.consumers`;
  - a runtime `Load` or `Clear` that changes them changes nothing until the
    next boot.
- Live FDT bytes are unchanged after loading and every lookup.
- Hardware: a machine whose vendor DT lacks a panel rotation boots with it from
  its embedded description, without a confd setting.

## 13. Settled questions

1. Naming: object `/kernel/firmware/machine`, root compatible
   `auxiliaryos,machine-description`.
2. Bootloader-supplied descriptions: not supported (section 5.3).
3. `__symbols__` labels: not supported (section 4.1).
4. Schema ownership: consumers own their sections and properties; section 8 is
   the central registry; the core checks structure only (section 2.3).
5. Privilege: existing `NS_CAP_SYS_ADMIN` with root, checked and audited by the
   bus dispatcher from credentials recorded at call time; no new capability
   (section 5.2).
6. Trust: privilege, the narrow registry and read-once validation are the
   boundary; paths and mounts are not (section 5.3).
7. `Clear` returns to the embedded selection (section 6.3).

## 14. Implementation plan

After two non-author reviews approve this document, the implementation lands on
`feature/machine-description` in the existing worktree, in the order of section
11. The first `devices` consumer is panel rotation (section 7), so that a vendor
DT lacking the panel rotation boots with the right orientation and no confd
setting.

## Appendix A. Review round 1 (DeepSeek V4 Flash, on `8ca531fc2`)

| # | Finding | Change |
|---|---|---|
| 1 | Selection cannot be reused unchanged; universal descriptions shadow others | Selection result with fitted names (6.1); `match-*` or `fallback` required (4.1, 5.1) |
| 2 | Resolution rules contradictory | One resolution order (4.2): validate, fit, gate, resolve enabled non-root candidates, per-property duplicates; entry-level versus whole-description failures separated; machine-checkable `target-path` rule (4.1) |
| 3 | Description over DT forms a quirk table; SMBIOS OEM types steer drivers | Description fills gaps only, DT wins, shadowed entries reported (1, 7); SMBIOS raw and OEM types rejected unless registered (8) |
| 4 | No confd-to-kernel path; form factor is per display | Display core owns rotation, user setting via its existing kconf watcher keyed by output device (7); machine-wide form factor dropped (8) |
| 5 | `machine_dtb=` late versus early availability | Only the embedded set is promised before probe; `machine_dtb=` is a late replacement; highest-priority valid source wins (6.2) |
| 6 | Transaction, notification, generation undefined | Prebuild then single publish, rollback on failure, own generation bumped on real change, `Clear` semantics, notification after publish (6.3) |
| 7 | Listener and reference lifetime incomplete | Unsubscribe with in-flight wait, context, worker execution, coalescing, pointer lifetime, copying helpers (9) |
| 8 | Capability and audit impossible with mode-only checks | Handler-level check of root plus existing `NS_CAP_SYS_ADMIN`, every call logged (5.2) |
| 9 | Runtime `Load` and `LoadSnapshot` bypass trust | All entry points through the core; trusted locations for runtime too; `LoadSnapshot` removed (5.3, 10) |
| - | Wording "never touched" | Now "never modified" (1) |
| - | Test gaps | Added to section 12 |

## Appendix B. Review round 2 (Tencent HY4, on `fbba0170c`)

| # | Finding | Change |
|---|---|---|
| 1 | `target-path` judged by the first compatible, resolved by the whole list | Judged by every string of the list against the same candidates as resolution (4.1); test with a unique second string (12) |
| 2 | Entry rejection and whole rejection coexist; SMBIOS fate unclear on a panel miss | Two failure classes: only section 5.1 rejects the whole; resolution failures mark an entry or property, other sections still apply (4.2, 4.3, 5.1, 6.1) |
| 3 | Handler cannot see capabilities or refused calls | ipcbus records the capability set when a call is queued; `kobject-bus` methods declare a capability mask and `audited`, and the dispatcher checks and audits allowed and refused calls (5.2, 11) |
| 4 | Path and mount state are not a security boundary | Stated threat model: privilege, narrow registry, read-once validation with `FILE_NOFOLLOW`; trusted locations dropped; security-relevant properties barred from the registry (5.3, 8) |
| 5 | Transaction does not cover eventual consumers | Atomic outputs versus eventual consumers; `Load` returns at publication; per-consumer applied generation and per-target failures in `Info.consumers` (6.3, 8, 9, 10) |
| 6 | Display rotation and its kconf watcher do not exist in the baseline | Dependency on `feature/display-output-rotation` named, with its identity, watch start, retry and fallback behaviour (7, 11) |
| 7 | `devices/*` can still grow into a per-machine quirk table | Three tests for every registered property: a DT binding defines it, a generic consumer reads it, it records hardware (2.2, 8) |
| 8 | Reference, unsubscribe and Snapshot generation races | Reference source of every read stated; listener state machine with queued and pending runs; copying helpers return the generation; Snapshot carries both generations (6.4, 9) |
| 9 | `Clear` back to `machine_dtb=` conflicts with trust | `Clear` returns to the embedded selection (6.3) |
| 10 | Description and firmware table generations mixed | Both kept apart and shown: `descriptionGeneration` and `tableGeneration` (6.4, 10) |
| 11 | `fitted[8]` has no overflow rule | At most 8 `match-*` nodes, a structural check (4.1, 5.1, 6.1) |

## Appendix C. Revision 5: a dependent design

docs/design/uart-gamepad-mcu.md needs a machine fact that the DT lacks: which
UART a microcontroller is wired to. Revision 5 adds:

- the boot-only kind (6.3): read once from the embedded set before probe, and
  never changed by runtime sources;
- the `devices/*` `serial-port` registry row (8), argued against the three
  tests of 2.2 through the serdev child binding it stands in for.

## Appendix D. Revision 6: described serdev children

Both reviews of the dependent gamepad design (round 4) found that the
`serial-port` row bypassed the generic path: GENI asked a gamepad-specific
predicate, and the driver bound the power node. The decision is that the
device binds exactly like a DT serdev child. Revision 6:

- replaces the `serial-port` row with `serdev-children` (8), argued against
  2.2 through the serdev child binding;
- describes the child in the description's own tree, never in the live FDT (1,
  4.4);
- defines which `of_*` calls work on a described node, and rejects properties
  that would need a cross-tree phandle or a DT parent (4.4);
- adds `machine_description_children()` and `machine_description_ref()` (9);
- limits allowed child compatibles per row (8);
- adds the tests (12).

## Appendix E. Revision 7: review of the described children (Tencent HY4, round 5 of docs/design/uart-gamepad-mcu.md)

| # | Finding | Change |
|---|---|---|
| 1 | A phandle in a description could resolve to a wrong description node | `phandle` is a structural failure anywhere in a description (4.4, 5.1) |
| 2 | A deny-list of properties left the rest open | A closed per-compatible property list in the registry row (4.4, 8) |
| 3 | `machine_description_ref()` overloaded `ENOENT`; `bus` was a free string | `machine_description_is_described()`, distinct `ENOENT` and `EINVAL`, and an enum bus (9) |
| 4 | "Fails with `EINVAL`" was wrong for calls that return `ENOENT` | No special-casing: a described child gives the same result as a live child with the same properties (4.4, 12) |
| 5 | The QCA conflict had several meanings | Live > described > legacy heuristics, and each child's outcome is reported in `Info.consumers` (4.4) |
| 6 | Section 4.4 was placed inside 4.1 | Moved after 4.3 |

## Appendix F. Revision 8: the device model of described children (DeepSeek V4 Flash, round 5 of docs/design/uart-gamepad-mcu.md)

| # | Finding | Change |
|---|---|---|
| 1 | How a described child becomes a device was undefined | The device core's DT scan creates it under its target's device, next to live children, and nothing else does (4.4) |
| 2 | `power-node` had no binding or check | The row names its binding and adds activation checks: exactly `default` and `sleep`, and no matching driver (4.4, 8) |
| 3 | Serdev controllers have one client | At most one child per `serdev-children` (4.4, 8) |
