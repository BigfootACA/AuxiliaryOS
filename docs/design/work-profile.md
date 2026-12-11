# Work profiles and package isolation

A work profile is a data domain attached to one full user in the managed
user catalog. The relationship controls its lifecycle; it gives neither
Unix account read access to the other's files. A new work profile starts
quiet. Clearing quiet only makes it eligible for a later seat switch.
Catalog operations do not launch packages, establish a seat, or terminate
processes. Do not enable a managed App launcher on this contract alone.

The offline writer checks its expected catalog revision before a quiet
request, including a no-op. Setting the current value succeeds without
advancing the revision. Changing it commits one revision with the same
domain ID, parent and home. A full user cannot be marked quiet. Removing
a full user with a work child returns `EBUSY` before recording any
deletion intent, regardless of the child's quiet state. Remove the child
explicitly first. An uncertain storage error requires reopening the store.

## Interfaces needed for isolated App groups (M3)

| Owner | Contract |
| --- | --- |
| User manager | Resolve a live domain to its Unix UID/GID and lifecycle state from the sole durable catalog. The seat separately supplies the active domain and a fresh generation. Only authenticated management calls may select a target for another UID. A label, a parent ID and a claimed domain in an App request are not credentials. |
| Package manager | Keep a single runtime UID allocator. Persist installations and runtime history by (domain, package kind, canonical ID, signer lineage). Keep the global publisher and version floor. The same signed archive installed in two domains has two data roots, independent install records and different non-reusable runtime UIDs. |
| App launcher (appuid A2) | Before dropping groups and UID/GID, give the child private mount and IPC namespaces, bind only its own data at `/app/data`, hide the underlying stores and homes, and give it a private temporary directory. Abort on any setup failure. |
| Scope manager (A3) | Attach the child to an instance scope before releasing exec. Stop, Clear, Remove and fencing must operate on the right domain and wait for its whole scope, including descendants, to empty. |
| Identity lookup (A4) | Authorized services use pkgd Identify with the runtime UID stamped on the current request to resolve domain, owner, package identity and signer. A removed or unknown UID cannot authorize a request. No fallback to the parent account. |
| Configuration and portal | Select the private App namespace by runtime UID, including for forked children. Bind grants to the installation and signer. Resolve chooser requests against that domain's home and check caller and seat generation again before returning a descriptor. |

Use the domain key throughout the pkgd transaction: index, archive mount,
data directory, configuration reconciliation, instance lookup and rollback.
Removing the work installation must not remove the personal archive mount
or change its grants. Existing global history with no provable owner reserves
its old runtime UID; it cannot be assigned to the first domain to log in.

In the headless integration test, install the same signed App into a personal
domain, its work domain and a second full domain. Require three distinct
runtime UIDs and three different values for the same private path and config
key. First prove each App can read its own value, then check denial between
domains in both directions. Update, clear, remove and reinstall in the work
domain; verify the personal installation, data and grants survive, and the
work installation does not inherit revoked grants. Exercise a forked child
and a stale chooser reply across fencing. Missing methods, denied installs
and tests using root instead of the real App UIDs cannot establish isolation.

M3 remains blocked until A2–A4 and a trusted domain context are available.
Production switching additionally requires a seat supervisor that fences
input, display and service access before revealing the next domain. Until
then, quiet is durable catalog state only.
