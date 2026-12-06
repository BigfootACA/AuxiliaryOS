# Security policy compiler and policy database (S4.2/S4.3)

This specification defines the interface between the host policy compiler and
the kernel policy database. It is not the SELinux binary format. The policy is
stored by confd; its source and output are not trusted merely because they
contain a digest. A policy update is authenticated by confd using a detached
Ed25519 signature and an image-provided public key before submission to the
kernel. Signature verification and key management belong to S4.3.
The kernel must also require `CAP_MAC_ADMIN` and `security { load_policy }`
for policy replacement, and the installed policy must restrict that operation
to the trusted verifier or its trusted helper. Otherwise a privileged caller
could bypass confd and submit an unsigned policy directly. Bootstrap loading
must be rooted in the authenticated system image.

## Language and checks

Sources are sorted by path in bytewise lexical order and parsed in that order.
All source files form one policy. Names must be declared before use. Duplicate
declarations and references to undeclared names are errors. Identifiers in
the global namespace include classes, types, attributes, booleans and
tunables; permission names are local to their class. A policy must contain
exactly one `policy_serial N;`, with N a nonzero unsigned 64-bit integer.
The kernel accepts a new serial only if it exceeds the installed serial.

The base policy declares classes and their ordered permissions. Class IDs and
permission bits are derived from that same definition when generating the
kernel's class and permission header. Reordering or changing these declarations
requires the kernel and its policy to be rebuilt together. A class has at most
64 permissions. A compiler must reject references to an undeclared class,
permission, type, attribute, boolean or tunable. The generated header exposes
`AUXPOL_CLASS_LIST(X)` and `AUXPOL_PERMISSION_LIST(X)` so the kernel can build
its expected names and IDs. Before accepting a policy the loader must compare
the entire class and permission table with that built-in definition, including
names, order, counts and bits. A mismatch is a fatal error.
`data/security/00-classes.te` supplies the initial declarations named in the
S4 design; it is a partial base, not a complete enforcing policy. Additions must
be made there before compiling both the kernel's header and its policy.

Types may belong to attributes. An access rule expands its source and target
type sets, including attributes, complements and `self`, to concrete types.
The compiler checks the intersection of each neverallow against all allow
rules. This includes every branch, including constant-false and unselected
tunable branches, regardless of whether the branches could be enabled
simultaneously. Conditions only affect emitted access rules, not these checks.
An overlap in source, target, class and any permission is a fatal error. A
neverallow is not emitted into the binary. Reports list effective allow,
auditallow and dontaudit permissions per source domain, including the boolean
condition for conditional rules.

`tunable` selects a branch at compile time. Only its selected branch's access
rules appear in the policy, and it cannot be changed at runtime. A `bool` has a
default value and may be changed at runtime only by confd acting for a caller with
`CAP_MAC_ADMIN`. Boolean expressions use `not`, `and`, `or`, `xor`, and `eq`.
The kernel must restrict direct boolean updates to the trusted confd path;
possession of `CAP_MAC_ADMIN` alone does not establish that a call came from
the verifier.
Their precedence, from highest to lowest, is not, eq, and, xor, or; binary
operators of equal precedence associate left to right. Parentheses override
precedence. Constraint expressions use not, comparison, and, or in that order.
The words `true`, `false`, `self`, `not`, `and`, `or`, `xor`, `eq`, `ne`,
`dom`, `domby`, and `incomp` are reserved and cannot name a global symbol.
The constraint variables `u1`, `u2`, `t1`, `t2`, `r1`, `r2`, `l1`, `l2`,
`h1`, and `h2` are also reserved.
The kernel switches the active rules atomically and increments its AVC
generation on a boolean change. An entry with an older generation is invalid.

`constrain` and `mls_constrain` use postfix expressions. Their variables are
`u1`, `u2`, `t1`, `t2`, `r1`, `r2`, `l1`, `l2`, `h1`, and `h2`. The comparison
operators are `eq`, `ne`, `dom`, `domby`, and `incomp`; logical operators are
`not`, `and`, and `or`. A type or attribute name is a type-set operand.
Operands of a comparison must have compatible kinds; dominance comparisons
apply only to level operands. A constraint has at most 64 nodes and requires
at most 16 stack slots. Compiler and loader independently validate operator
types, node count, stack bounds, and that exactly one boolean remains.

`file_context` assigns a literal absolute path prefix to a context. Matching
uses the longest complete path component prefix. Wildcards and regular
expressions are rejected. A source construct which cannot be preserved must
be rejected, not silently discarded.
The language declares categories as `category c0;` and levels as, for example,
`level s0 { c0 c1 };`; an empty category set is permitted. Contexts have the
form `user:role:type:level` with an optional `:category,...` suffix. Version 1
accepts users `system_u`, `user_u`, `app_u` and roles `object_r`, `system_r`,
`user_r`, `app_r`; type, level and categories must have been declared. The
level's category set is the maximum permitted set. Categories in a context
must be unique members of that set. Contexts use ASCII in version 1.

## Binary container

All integers are unsigned and little-endian. Offsets are absolute byte offsets
from the beginning of the file. Arithmetic and bounds checks must precede
allocation and dereference. There are no native C structures in the file.
The entire file is at most 16 MiB and a section at most 8 MiB. Reserved fields
and unknown flag bits must be zero. The digest is SHA-256 of the entire file
with the 32-byte digest field replaced by zero bytes. It provides integrity
checking and a cache key, not authenticity.

The fixed header occupies 80 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 8 | `AUXPOL\0\1` |
| 8 | 4 | format version, 1 |
| 12 | 4 | header size, `80 + 24 * section_count` |
| 16 | 8 | serial |
| 24 | 4 | section count, at most 64 |
| 28 | 4 | zero |
| 32 | 32 | SHA-256 digest |
| 64 | 16 | zero |

The header is followed by `section_count` 24-byte section descriptors:
`u32 id, u32 flags, u64 offset, u64 length`. Descriptors are sorted by
nondecreasing offset. IDs are unique. Sections must be contained in the file,
start at or after `header_size`, and not overlap. Flag bit 0 means an unknown
section is optional; an unknown section without that flag is rejected. Known
sections have zero flags. Gaps are zero-filled. The loader rejects an invalid
header, duplicate sections, nonzero reserved data, bad bounds, overlaps,
unsupported mandatory sections, malformed records or a mismatched digest.

The required sections are listed below. Empty fixed-record sections have zero
length. Their length must be an exact multiple of the record size. Indices are
zero-based; `0xffffffff` denotes no optional reference. Every index and range
is checked against the corresponding section before it is used. A range is
`first, count`; it is valid only when `first <= total` and
`count <= total - first`. The compiler emits sections in ascending ID order.

| ID | Section | Record, in field order |
| --- | --- | --- |
| 1 | strings | NUL-terminated UTF-8 strings; byte zero is the empty string |
| 2 | classes | `u32 name, first_perm, perm_count, reserved` |
| 3 | permissions | `u32 name, class_index` |
| 4 | types | `u32 name, flags` |
| 5 | attributes | `u32 name, first_member, member_count, reserved` |
| 6 | attribute members | `u32 type_index` |
| 7 | access rules | `u32 source, target, class_index, kind; u64 permissions; u32 condition, reserved` |
| 8 | transitions | `u32 kind, source, target, class_index, result, name` |
| 9 | booleans | `u32 name, default_value` |
| 10 | conditions | `u32 first_node, node_count` |
| 11 | boolean nodes | `u32 opcode, argument` |
| 12 | constraints | `u32 class_index, first_node, node_count, reserved; u64 permissions` |
| 13 | constraint nodes | `u32 opcode, argument` |
| 14 | MCS categories | `u32 name` |
| 15 | MCS levels | `u32 name, first_category, category_count, reserved` |
| 16 | level categories | `u32 category_index` |
| 17 | non-file contexts | `u32 kind, key, context, reserved` |

String fields are byte offsets to the start of a complete string in section 1.
Strings must be valid UTF-8 with no embedded NUL and identifiers must be
nonempty. Permission records for each class occupy its contiguous range and
name that class. Permission bit N refers to the Nth permission in that range;
bits beyond the range are invalid. Type flags are zero in version 1. Attribute
and MCS member ranges contain unique, in-range indices.

An access-rule kind is 1 allow, 2 auditallow, or 3 dontaudit. Its permissions
must be nonzero and valid for its class. `condition` is either the optional
sentinel for an unconditional rule or a condition index; a rule is active
when that expression evaluates true. A compiler represents a false branch
using the logical negation of its condition. Nested conditions are combined
into a single expression. Multiple active rules for a tuple are combined by
ORing permission masks separately for each kind.

A transition kind is 1 type transition or 2 domain transition. For a type
transition `source`, `target`, `class_index` and `result` are type, type,
class and type indices; `name` is an optional string offset. For a domain
transition source, target and result are type indices, class is the sentinel,
and name is the sentinel. Ambiguous duplicate transitions are rejected.

Boolean-node opcodes are 1 boolean reference, 2 not, 3 and, 4 or, 5 xor and
6 eq. Opcode 1 has a boolean index as its argument; other arguments are zero.
Evaluation is postfix, bounded to 64 nodes and 16 stack slots; both producer
and consumer must reject underflow, overflow and non-singleton results.

Constraint-node opcodes are 1 variable, 2 type, 3 attribute, 4 eq, 5 ne,
6 dom, 7 domby, 8 incomp, 9 not, 10 and, 11 or. Opcode 1 argument values
0 through 9 correspond in order to the variables listed above; opcodes 2
and 3 refer to a type or attribute index; other arguments are zero.
Comparisons consume two compatible operands and push a boolean. Logical
operators consume booleans. `t1` or `t2` compared with an attribute tests
membership; `ne` negates that test. A type comparison must include `t1` or
`t2`. Level dominance is MCS category-set
containment. A failed constraint removes the specified permissions from the
access decision. The loader must reject any unsupported expression rather than
ignoring it.

Section 17 record kinds are 1 `ipcbus_context`, 2 `device_context`, 3 `genfs`,
4 `fs_use_xattr`, and 5 `file_context`. The context is the complete context
string described above. Kind 1, 2 and 5 keys are absolute paths; kind 3 keys
are filesystem names
followed by `:` and an absolute path; kind 4 keys are filesystem names. Paths
are ASCII, have no `:` or empty, `.` or `..` components, and have no trailing
slash except for `/`. A kind 2 key may contain `*`, matching zero or more
bytes other than `/`; other wildcard syntax is rejected. Duplicate keys within
one kind are errors. For kinds 1, 3 and 5, the most specific matching prefix is
the longest one ending at the path end or a `/` boundary; `/` matches every
absolute path. For kind 2, the
matching pattern with the most non-wildcard bytes wins, with source order
breaking ties. Kind 4 matches the filesystem name exactly. If no record
matches, the caller applies the relevant subsystem's documented fallback.
Unknown kinds, invalid keys and invalid context strings are rejected.

Kind 5 additionally rejects `(`, `)`, `|`, `+`, `^`, `$` and backslash. It is
used for initial kernel creation, including initramfs extraction, after an
explicit fscreate label or type transition. Ordinary process creation inherits
the parent label unless a type transition or fscreate label selects another.
Existing files change only through an authorized relabel operation. Forced
mount contexts take precedence; KIFS and other immutable objects use genfs.
This S4.5 extension preserves the v1 record layout; older loaders reject its
unknown context kind instead of publishing a label they cannot interpret.

These context matching rules refine a gap in the original S4.2/S4.3 decision;
the kernel implementation must use these exact rules. Runtime boolean guards
apply to access rules only. A compiler rejects a runtime-conditional transition,
constraint or context. A tunable may condition any of those constructs.

The reference compiler accepts ASCII identifiers and strings, and limits each
symbol category and the number of contexts and constraints to 256, and source
rules and transitions to 16384. It also rejects a policy when expansion and
checking exceed its work budget. These are compiler limits, not permission to
skip loader validation. `--report`, `--header` and `--sha256` name the optional
human report, generated class header and hexadecimal embedded digest output.
The digest output is the container digest defined above, not the SHA-256 of
the final file including its nonzero digest field. Failed compilation preserves
an existing output file; a successful compilation replaces it atomically.

## Audit drafts

`secpolc --audit2allow [-o draft.te] LOG...` reads JSON Lines security logs
and writes candidate allow rules to the named file or standard output. Use `-`
to read standard input. It skips malformed records, non-denials, unknown
contexts and invalid policy identifiers, and removes duplicate rules. The
result is a draft for human review, not an automatically installed policy.
AVC records with unknown or invalid contexts are skipped and counted in a
diagnostic. Review the draft and compile it together with the complete existing
policy, including all neverallow rules and constraints. A set of declarations
alone cannot enforce the existing policy's restrictions.

## Verification

The compiler must reject duplicate and undeclared names, malformed expressions,
out-of-range values, neverallow violations in either boolean branch, and
constraint or condition stack limits. Test policies exercise both success and
failure; a failed compilation must not publish a new policy output.
Reusable loader fixtures cover truncation, bad offsets, overlapping sections,
bad magic and version, digest mismatch, and serial rollback. Mutations testing
structural validation have a recomputed digest so that the loader reaches the
intended check. The loader validates the entire candidate before atomically
replacing the installed policy and preserves the old policy on failure.
