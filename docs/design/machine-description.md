# Machine descriptions

Design date: 2026-11-29. Source baseline: `0600aa64b` (`feature/sm8750`).
Status: design for review by two non-author model families; implementation
starts only after this document is final. Revision 3 answers review round 1
(appendix A). The SMBIOS-only mechanism it generalises is described in
section 3.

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
    compatible: the node has no `compatible`, or its first compatible string
    also appears on another enabled node of the live DT. Resolution checks this
    and rejects a `target-path` entry whose target could be named by
    compatible.
  - Labels from the live DT's `__symbols__` are deliberately not supported:
    they are optional, change when firmware is rebuilt, and would add a third
    resolution path.
- `match` names a `match-*` node of the same description.
- Property names and units follow the DT binding they stand in for (for
  example `rotation` counts counter-clockwise like panel-common).

### 4.2 Resolution order

Resolution runs once when a description becomes active, in this order:

1. **Validate** the whole description (section 5). Any failure rejects the whole
   description; see section 6 for what is used instead.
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

## 5. Validation and security

### 5.1 Validation

A description is rejected as a whole, never partly applied, when any of these
fails:

- the blob is a valid FDT with one of the two root compatibles;
- size at most 64 KiB, node depth at most 4, at most 64 `devices` entries;
- property values at most 256 bytes; strings NUL-terminated, at most 255 bytes;
- at least one `match-*` node or `fallback` (section 4.1);
- every `devices` entry has exactly one target property, and `match` where
  required, naming an existing `match-*` node;
- the `smbios` section passes the SMBIOS schema and its type allowlist
  (section 8).

Embedded descriptions are validated by the same checker at build time; a
failing file fails the build.

### 5.2 Privilege and audit

- The machine object's `Load` and `Clear` methods are reachable by any caller at
  the bus level; their handlers require `uid == 0` and the existing
  `NS_CAP_SYS_ADMIN` capability. Checking in the handler, rather than through
  the method mode alone, lets every call be logged, refused or not, with
  caller, requested source, result and the new generation.
- No new capability is introduced.

### 5.3 Trusted sources

- **No bootloader-supplied descriptions.** A blob passed through `/chosen` or a
  similar boot parameter is deliberately not supported: anyone able to change
  boot parameters could inject one. Adding such a source later requires its
  own security review.
- **Every entry point goes through the machine core**, including the old SMBIOS
  object's `Load` and `Clear` and `smbios_description_load()`. There is no
  second path that skips validation or audit.
- **Files only from trusted locations**: a path inside the initramfs, or on a
  filesystem mounted read-only, opened without following symlinks out of it and
  checked again after open. This applies to `machine_dtb=`, its alias
  `smbios_dtb=` and runtime `Load`. Existing `vfat://` URLs keep working when
  the volume they name is mounted read-only (tested).
- **`LoadSnapshot` is removed.** It takes an arbitrary caller file descriptor,
  which cannot be shown to come from a trusted location. `Snapshot` (read-only)
  stays.

## 6. Selection, sources and lifecycle

### 6.1 Selection

Selection keeps today's fitting rules but returns a result:

```c
struct machine_description_selection {
	const void *blob;          /* chosen description, NULL when none */
	int rank;                  /* best compatible index, as today */
	bool fallback;
	const char *fitted[8];     /* names of the match-* nodes that fitted */
	size_t fitted_count;
};
```

The old `smbios_dt_select()` stays as a wrapper with its old result. Among
candidates the highest-priority *valid* one wins: a candidate that fits but
fails validation is rejected, recorded in `Info`, and selection continues with
the next candidate; it is never silently treated as a non-match.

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

`Load` and `Clear` (and a late `machine_dtb=`) run one transaction:

1. read, validate and select (sections 5 and 6.1);
2. resolve references (section 4.2);
3. **prebuild every mandatory consumer output**, today the SMBIOS tables;
4. if any step fails, keep the old state entirely and return the error;
5. otherwise publish under one lock: the new description, its resolution and
   the prebuilt outputs together, and bump the **description generation** by
   one, only if the content differs from the active one;
6. after publishing, notify listeners (section 9) and send `Replaced`
   (section 10).

- `Clear` returns to the boot-time choice: the `machine_dtb=` description if one
  was loaded at boot, otherwise the embedded selection, otherwise none.
- The description generation is separate from the global firmware table
  counter; SMBIOS `Info.generation` reports the description generation.
- A notification failure does not roll back a published replacement. The
  `Generation` property is authoritative; a listener that missed a notification
  sees a newer generation at its next read.
- What a replacement means for each consumer is fixed in section 8.

### 6.4 Storage

The active description is a private, validated FDT blob with its resolution and
a generation counter. Lookups hold a reference, so a replacement never frees a
blob in use.

## 7. Precedence

One order applies to every value a description can supply (first wins):

1. **User setting** in confd, when the consumer registers one;
2. **Live DT** property;
3. **Machine description** (`machine` or `devices/*`);
4. **Kernel default**.

A description entry for a property the live DT already states is *shadowed*:
it is not used and `Info` lists it, so a stale description cannot override a
correct DT.

Rotation, the first `devices` consumer, follows this exactly. Its single owner
is the display core in the kernel:

- at bind, it takes the panel node's DT `rotation`, otherwise the resolved
  description entry's `rotation`, otherwise 0;
- the user setting `/display/rotation/<output device>` reaches the kernel
  through the display core's existing confd watcher (kconf), keyed by the
  output's device name; when present it wins and the output re-applies at
  once; when deleted the output returns to the value above.

## 8. Registry of consumers and properties

| Section / property | Owner | Units and semantics | Precedence | After runtime replacement |
|---|---|---|---|---|
| `smbios`, standard types | firmware tables | `include/dt-bindings/firmware/smbios.h`, named form | description > generated baseline | regenerated in the same transaction (section 6.3) |
| `devices/*` `rotation` | display core | degrees, counter-clockwise, panel-common | section 7, user setting `/display/rotation/<device>` | re-applied at once to outputs without a user setting |

SMBIOS restrictions: only standard informational types in their named form are
allowed. Raw data and OEM types 128 to 255 are rejected, because consumers such
as WiFi board-file selection read OEM strings to choose a firmware variant,
which section 2.2 excludes. An OEM type can only be added with a registry row
naming its consumer and passing review.

`machine` has no registered property yet. A display's desktop type is per
display (`docs/design/form-factor.md`), so if a description ever supplies it,
it is a `devices` entry targeting that display's panel and only a default under
the user's choice, never a machine-wide value.

A new consumer or property is added to this table, with its binding, owner,
precedence and replacement behaviour, in the same change that first reads it.

## 9. Kernel API

`include/kernel/firmware/machine-description.h` (names illustrative):

```c
/* Reference to the active description; NULL when none. */
struct machine_description *machine_description_get(void);
void machine_description_put(struct machine_description *desc);
uint64_t machine_description_generation(const struct machine_description *desc);

/*
 * Registered properties. Returned pointers point into the description and are
 * valid only until the matching machine_description_put().
 */
int machine_description_read(const struct machine_description *desc,
	const char *section, const char *property, const void **value, int *len);
int machine_description_node_read(const struct machine_description *desc,
	const of_node *node, const char *property, const void **value, int *len);

/* Copying helpers that take and drop their own reference. */
int machine_description_node_read_u32(const of_node *node,
	const char *property, uint32_t *value);
int machine_description_node_read_string(const of_node *node,
	const char *property, char *buffer, size_t size);

/* Replacement listeners. */
struct machine_description_listener {
	void (*replaced)(struct machine_description_listener *listener,
		struct machine_description *active);
	void *context;
	/* private: list linkage, in-flight count */
};
int machine_description_subscribe(struct machine_description_listener *listener);
void machine_description_unsubscribe(struct machine_description_listener *listener);
```

- `machine_description_node_read()` compares the node with the entries resolved
  at activation; it never searches the live tree again. A shadowed property
  returns `ENOENT`, as the DT value applies.
- Listener callbacks run one at a time on a dedicated kernel worker, in task
  context, after publication. `active` holds a reference for the duration of
  the call; a listener that keeps it takes its own.
- `machine_description_unsubscribe()` waits for an in-flight callback of that
  listener to return; after it returns the callback is never called again, so
  the listener may be freed. Callbacks must not unsubscribe themselves.
- Replacements that happen while a callback runs are coalesced: each listener
  is called again with the newest description, never with a stale one.

## 10. Bus interface

A new object `/kernel/firmware/machine`, following the ipcbus rules
(properties are state, methods are actions, channels are events):

- Properties: `Info` (file, fitted `match-*` names, inactive, rejected and
  shadowed entries with reasons), `Generation`, `Source`, `Machine` (the
  `machine` section), `Devices` (each resolved entry with its node and
  properties).
- Methods: `Load`, `Clear` (privileged and audited, section 5.2), `Show`.
- Channel: `Replaced`, sent after publication with the new generation; a send
  failure is logged and does not affect the published state.
- `/kernel/firmware/smbios` keeps `Info`, `Table`, `Capabilities`, `Show` and
  `Snapshot`; its `Load` and `Clear` forward to the machine object;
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
5. Route the SMBIOS object's `Load` and `Clear` through the core; remove
   `LoadSnapshot`.
6. Add the API, bus object, registry checks and the rotation consumer.
7. Add a description for the first machine that needs one.

## 12. Tests

Named assertions, run in QEMU (`driver_selftest=` fixtures and a `virt` boot
with an embedded test description):

- Selection: exact versus fallback, rank, old and new root compatibles; the
  fitted-names result; a description without `match-*` or `fallback` rejected;
  a fitting but invalid description rejected and the next candidate selected.
- Validation: each limit of section 5.1 rejects the whole description; an
  unregistered property reported and not served; SMBIOS raw and OEM types
  rejected.
- Resolution: `target-compatible` with `match` resolves; an entry gated by a
  match that did not fit is inactive and does not collide with its counterpart;
  a disabled node with the same compatible is not a candidate; the root is
  never a candidate; two candidates and zero candidates reject the entry while
  the rest applies; `target-path` to a node that has a unique compatible is
  rejected; duplicate properties reject both entries for that property.
- Precedence: a user setting overrides both; a DT property shadows a
  description entry, which `Info` lists; a description entry fills a missing DT
  property; the default applies when neither states it.
- Runtime replacement: an unprivileged and an unauthorised call are refused and
  both logged; an untrusted path, a symlink leaving a trusted location and a
  writable mount are refused; the `LoadSnapshot` method no longer exists; a
  failure in SMBIOS prebuild keeps the old description and tables; the
  generation bumps once per real change and not for an identical load;
  listeners run once per publication, coalesce bursts, and are never called
  after unsubscribe; a returned pointer stays valid until put; `Clear` restores
  the boot-time choice; concurrent `Load` and `Clear` serialise.
- `machine_dtb=` is applied after mount as a replacement, and consumers that
  registered re-apply.
- Rotation end to end: description entry applies at bind; a confd setting
  overrides it and re-applies; deleting the setting returns to it.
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
5. Privilege: existing `NS_CAP_SYS_ADMIN` with root, checked in the handler; no
   new capability (section 5.2).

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
