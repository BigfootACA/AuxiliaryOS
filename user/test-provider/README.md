# Scoped desktop fixtures

Providers are explicit test services. Build test images with
`TEST_FIXTURES=1 TEST_PROVIDERS=1` to embed their executable and immutable esysmgr units in
kifs. The normal build embeds neither. No unit starts automatically and no
assertions run during service startup.

`TEST_FIXTURES` selects immutable role probes independently of kernel
selftest configuration. KIFS always keeps the production confd; its test
variant is `/usr/bin/confd-test` in the test archive only.

The test command creates its own ipcbus connection and a `Lifetime` method at
`/tests/desktop-lease/<connection-id>`. It calls esysmgr `WatchClient` with
that path, member and its own connection ID, then `StartBound` with the unit
name. The manager watches the lifetime method before binding, so a client that
disappears between the two cannot leave a bound service behind. The manager
uses the authenticated sender connection ID and stores it in the kernel
binding of the service's publication connection. Callers cannot supply another
connection as a lease. Bus descriptors remain forbidden in queued messages,
preventing reference cycles.

The manager creates a separate publication connection and binds the declared
path nodes to that exact connection before executing the provider. It passes
this descriptor at FD 3. The provider reads its kernel-provided lease ID,
subscribes to Lifetime, checks its owner through /bus introspection and probes
it before publishing State. It holds no harness descriptor, so the harness
connection is free to die. The provider imports its publication descriptor;
creating a second connection cannot acquire the unit's names, even with the
same service role. A live binding cannot be replaced. Disconnect clears its
binding and advances the node generation while preserving the reservation.

An esysmgr `bus-own` declaration reserves path nodes before services start.
Publication requires that unit's kernel service role and the manager-bound
connection. The reservation persists after disconnect; the manager can bind
a replacement after the old connection closes. A caller-supplied run name,
integer, process ID or environment variable confers no authority.

For services that only declare `bus-own`, the manager also hands over a
publication connection. `ESYSMGR_BUS_FD` identifies it among the transferred
descriptors; the service imports that descriptor with `ipcbus_import`.
`bus-lease` additionally requires StartBound and binds its authenticated caller.
The descriptor and kernel binding carry authority; the environment number
only identifies the descriptor.

Each provider publishes `State` and `Changed` under
`/system/desktop-test/ff-provider-<kind>/<kind>`. Configure and mutation calls
require the authenticated caller connection, exact run name and current
provider epoch. Configure takes a seat and one or two distinct output IDs.
Every committed public state change advances `revision` once. A rejected or
filtered sample does not advance it. Injection uses a deterministic monotonic
`timeMs`; backwards timestamps fail with ESTALE.

| Kind | Configure | Inject and state |
| --- | --- | --- |
| display | `preset`: `phone-watch` or `watch-eink`; exactly two outputs | Bounded geometry, shape and refresh caps; `present` and `tick` distinguish submitted and completed model updates; E-ink requires periodic full refresh. |
| topology | Initial unknown angle and connected sensor | `angle` (-1 or 0..180), `connected`, `dock`; hysteresis and angle filtering, 200 ms dock debounce, tabletop regions, immediate detach. |
| policy | Unknown driving state and initial power limits | `driving`, `battery`, `thermal`, `requestedProfile`/`requestedMode`, `requestedHz`, `connected`; each profile publishes a TDP, Linux DVFS strategy and refresh cap, while unknown/missing driving restricts activity and connection or thermal/battery limits clamp the complete combination. |
| input | A leased seat and outputs; all touch slots unassigned | Numeric evdev events, trigger axes, hats/buttons, CEC focus, slots and unique tracking IDs, terminal SYN_REPORT, focus/lease cancellation. |

Input mutation enters through `/desktop/wm/test-ff-provider-input/Inject`.
This test endpoint accepts the same authenticated lease and emits the input
contract's validated reports; it exposes no kernel method proxy. It is a
fixture adapter for the explicitly selected test session. It does not claim
production window routing, gesture policy or compositor acceptance.

Closing the harness Lifetime method or exiting its process revokes the lease.
Revocation clears active state, makes driving unknown, and emits cancellation
for active touch slots and held controls once.
A revoked lease cannot configure or inject again.
Disconnecting the harness connection also closes the publication connection
and removes the provider objects.
The command stops the unit through esysmgr and waits for its objects to vanish.

Display state explicitly labels its evidence `model` and sets
`independentScanouts=false`. Model completion counters describe synthetic
timing, not hardware fences. The next refresh period starts at completion;
`watch-eink` pairs a 60 Hz round Watch with a 1 Hz E-ink display.
Independent scanout, visible region composition,
screenshots and hardware validation require separate integration evidence.
