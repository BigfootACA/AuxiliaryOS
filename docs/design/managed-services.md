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
| /system/device | Devices (paged), Get (encoded device ID), Blocks, Firmware | Read-only device information; administrators and deviced receive full details, other callers receive only Id and Status; only administrators receive firmware serials |
| /system/device | Events | Redacted hotplug event with sequence, action, device path and subsystem |
| /system/device/modules | List, Load, Probe, Unload, Events | Mutations require a system subject with SYS_MODULE and method execution permission; Events invalidates a cached list |
| /system/power | Policies, Devfreq, Backlight, Thermal, Cooling | Query arrays of devices and their current readings |
| /system/power | Battery, Charger | Read-only arrays updated from native power supply events |
| /system/power/thermal | Status, Changed, NotificationState | Read-only thermal severity published by thermal-status; powerd owns the parent /system/power bus |
| /system/power | SetChargeLimit | Set a provider's charge stop threshold (0–100 percent); requires a system role or the power group |
| /system/power | SetGovernor, SetLimits, SetLevel, SetThermalPolicy | System subject or power group; the last operation casts a cooling vote and cannot lower a kernel trip |
| /system/usb | Devices, Functions, SetComposition | Page host devices, inspect gadget functions or select adb; composition changes require an administrator |
| /system/usb | Ports, SetAuthorized, SetDefaultAuthorized | Ports returns topology and admission state. Administrators, usbd, or portald may change admission |
| /system/usb/storage | Luns, Switch, AddLun, RemoveLun, Eject, TestComposition, ConfirmComposition | Administrators, usbd, or portald may inspect backing paths or change storage |
| /system/usb/adb | Ports, Pending, Authorize | Only portald can inspect challenges or answer them; usbd alone calls the native ADB methods |
| /system/network | SocketSnapshot, DhcpState | netd derives the client identity and manages network policy |
| /system/network | HelperStatus | Reports which managed helpers have answered netd's control ping |
| /system/network | RfkillList, SetRfkill | List radio switches; network administration is required to change a switch |
| /system/network/Wifi/<radio> | Info, State, Scan, ScanResults, Join, Disconnect | Public status and regulatory information; netd owns scan and connection policy. Join takes credentials on a secret method and creates a temporary profile owned by the caller |
| /system/network/{Dhcp,Dns,Modem}/Control | Service-specific control operations | Only the netd service can instruct the helper; each helper runs as its own unit |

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
