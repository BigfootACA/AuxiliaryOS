# Native sensor framework

The native sensor interface uses `/kernel/sensor` on ipcbus. The initial
access policy is intended to restrict sensor metadata, samples and collection
notifications to the existing privileged credential model. Receive-pool
mappings are replaced with zero-filled read-only memory when a task changes
its effective ids, including mappings inherited across fork. Receives also
drop records whose subscription was made with different ids. The userspace
library maps an unprivileged bus again after such a change; a pool that has
carried sensor or uevent data stays revoked. The future service identities and
their narrower permissions are not yet available.

`MountMatrix` reports nine signed integers in micro units. A device without a
`mount-matrix` property uses the identity matrix; decimal DT entries are
converted by truncating beyond six fractional digits. Invalid or overflowing
entries cause the property read to fail.

The kernel event journal has separate privileged and public cursors. Sensor
events are recorded only in the privileged view; unrelated events appear in
both views. Event sequence numbers, replay cursors, retention and loss counts
are relative to the caller's view. A caller that changes credentials must read
a new sequence cursor before replaying events. A subscription made before a
credential change no longer yields records to the new ids.

Thermal providers publish directly through the native sensor core. Thermal
zones, sysfs and ipcbus consumers acquire their provider channel by Device Tree
phandle; there is no separate thermal provider registry. A thermal provider
that shares its Device Tree node with an ADC publishes a bridge sensor beside
the ADC's own. When both accept a channel, `io-channels` lookups take the ADC
and `thermal-sensors` lookups take the bridge; two sensors of the same kind
that accept one channel remain ambiguous.

## Later

The S4 MAC gate depends on #230 (LSM core) and #235 (MAC type enforcement).
Connect it at the sensor access check once those facilities are available,
and add domain-specific permission and denial tests. Until then, the existing
credential checks do not provide MAC domain separation.
The check can run under ipcbus spinlocks, so any future hook must not sleep.
