# Backlight discovery on ipcbus

Enumerate `/kernel/display/backlight` with `ListPage`. Each entry has a
positive integer `instance` and a `path` whose last component is that instance
in decimal. A removed registration's number is never reused during the boot,
even if the same device registers under the same class name. Use `Device` for
the device path and `Info.name` for the Linux backlight class name.

`Info.panel_output` is a boolean. It is true while a registered panel holds
the provider as its backlight, or while a panel-owned output is registered.
For a downstream DSI panel that drives a WLED through a wrapper, the wrapper
is the panel output; holding the inner WLED as a backend does not mark it.
Zero or multiple marked outputs are possible. The bit does not report panel
power or guarantee that brightness can be measured.

Subscribe to the collection's `Changed` channel before enumeration. A change
to the panel-output bit advances `Generation` and sends a collection
`Changed("Generation")` and an object `Changed` event. Re-read `Info` after
the event and retry discovery if the collection generation changed during
the read. Removal withdraws the entire object.

`Info` remains read-only (0444), and `Brightness` remains a reviewed property
(0664). Reviewed writes still require a host-root sender. Setting a disabled
provider records the next enabled brightness and does not turn it on. The
sysfs class name and permissions are unchanged.
