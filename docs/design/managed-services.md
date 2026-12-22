# Managed hardware and network services

A kifs unit declares its service role, account and bus prefixes. esysmgr
reserves the prefixes before starting services. Each service publishes on
the connection handed to it through ESYSMGR_BUS_FD; ESYSMGR_LISTEN_FDS counts
only sockets. A connection opened by another process cannot publish in that
prefix, even when it runs under the same UID. Unleased units use the manager
as their lifetime owner. Explicit leases retain their caller's lifetime.

A migrated kernel member can require a system role in addition to its mode
and ACL. This requirement survives changes to those permissions. Some
members, including EFI variable access, ADB authorization and socket
inventory, require one named service. Other kernel members retain their
documented permissions. Service handlers may check a received call's
kernel-captured role, unit and supplementary group membership.

| Public path | Operation | Access |
| --- | --- | --- |
| /system/device | Devices, Get, Blocks, Firmware | Read-only. Admins and deviced see full details; others only Id/Status. Firmware serials are admin-only. |
| /system/device | Events | Redacted hotplug event with sequence, action, device path and subsystem |
| /system/device/modules | List, Load, Probe, Unload, Events | Mutations require SYS_MODULE and a permitted service role; Events invalidates caches. |
| /system/power | Policies, Devfreq, Backlight, Thermal, Cooling | Query arrays of devices and their current readings |
| /system/power | Battery, Charger | Read-only arrays updated from native power supply events |
| /system/power/thermal | Status, Changed, NotificationState | thermal-status publishes severity on powerd's child bus. |
| /system/power | SetChargeLimit | Set a provider's charge stop threshold (0–100 percent); requires a system role or the power group |
| /system/power | SetGovernor, SetLimits, SetLevel, SetThermalPolicy | System role or power group; thermal votes cannot lower kernel trips. |
| /system/usb | Devices, Functions, State, SetComposition | Page host devices, inspect gadget functions and link state; composition changes require an administrator |
| /system/usb | Ports, SetAuthorized, SetDefaultAuthorized | Ports returns topology and admission state. Administrators, usbd, or portald may change admission |
| /system/usb/storage | Luns, Switch, AddLun, RemoveLun, Eject, TestComposition, ConfirmComposition | Admins, usbd, portald: storage changes; AddLun takes the caller's open regular file, never a path. |
| /system/usb/storage | Changed | Empty event: images, functions or the link changed. An unconfirmed test returns to the previous functions. |
| /system/usb/adb | Ports, Pending, Authorize | Only portald can inspect challenges or answer them; usbd alone calls the native ADB methods |
| /system/network | SocketSnapshot, DhcpState | netd derives the client identity and manages network policy |
| /system/network | HelperStatus | Reports which managed helpers have answered netd's control ping |
| /system/network | RfkillList, SetRfkill | List radio switches; network administration is required to change a switch |
| /system/network/Wifi/<radio> | Info, State, Scan, Join | Public status; netd owns scans and connections. Join stores a temporary caller-owned profile. |
| /system/network/{Dhcp,Dns,Modem}/Control | Helper operations | netd instructs each separately managed helper. |

System-only kernel members are reachable only by an administrator or their
mediating unit (bluetoothd, bootmgrd, deviced, netd, powerd, usbd). Other
service units, including dhcpd, dnsd and modemd, must use the /system
interfaces above.

`/system/power` belongs to powerd. Its bus defaults to 0444 so Battery and
Charger remain read-only properties; the read-only query operations remain
methods because each call returns a fresh snapshot of native provider state.
`hw_method()` masks that default by selecting 0555 for each method, and
`publish()` restores 0444 afterwards. thermal-status publishes only the child
`/system/power/thermal`.

Power writes carry `id` and `value`. CPU and device frequency writes also
carry `class` (`cpu` or `device`). Limits carry both `min_hz` and `max_hz`.
The client supplies a logical identifier, not a backend path. Authorizing
USB debugging is a portald decision; an answer contains the port, kernel
challenge ID and boolean decision. The backend validates the challenge and
expiry on delivery.

USB admission defaults to allowing new devices. SetDefaultAuthorized takes a
boolean and applies to later registrations. A held device can enumerate its
descriptors but cannot bind a driver or transfer data after registration.
SetAuthorized takes the device ID from Ports and an `authorized` boolean.
Blocking an active device unconfigures it and detaches drivers; a busy
device or claimed interface can return EBUSY. Authorization restores the
selected configuration. Removing the device ends that instance's decision.
