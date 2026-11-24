# Wallpaper service security

`wallpaperd` accepts IPCBUS calls only when the kernel stamped a host UID of
zero, a positive caller tgid, and a nonzero bus. The request payload contains
no identity field; IDs are CAS generations only. The State property and Events
channel are created read-only and the SetPreset method is mode `0100`.

The current kernel IPCBUS stamp has no trusted shell or Settings role. A host
UID 0 process launched by the desktop therefore remains indistinguishable
from the built-in shell until `appuid` adds a kernel-stamped application
role. The service code keeps this dependency explicit, and the wallpaper
selftest prints three `EXPECTED_FAILURE` assertions for a root App reading
State, subscribing to Events, and calling SetPreset. Those assertions become
enforced once appuid supplies the role; payload fields cannot satisfy them.

The service publication itself remains protected by esysmgr's trusted
`service` unit and `bus-own` reservation. No caller supplied path, UID, PID,
seat, or role is used for authorization.
