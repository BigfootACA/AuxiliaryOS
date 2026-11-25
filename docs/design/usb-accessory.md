# USB accessory gadget

Select `accessory` using the existing gadget composition control, for example
`usbctl storage test accessory 60` from a local console. The timed switch
restores ADB if it is not confirmed. This composition replaces the running USB
functions, so use a console independent of the USB connection.

The standby device accepts AOA 1.0 GET_PROTOCOL, SEND_STRING and START. The host
must supply nonempty, NUL-terminated manufacturer and model strings of at most
256 bytes each, including the terminating NUL. The other four AOA strings are
optional. After the START status stage succeeds, the gadget cycles its pullup
and enumerates as `18d1:2d00` with one vendor interface and a bulk endpoint in
each direction. A bus reset drops pending transfers; disconnect returns the
gadget to standby and clears the metadata.

The root-owned ipcbus methods at `/kernel/usb/gadget/accessory` are:

| Method | Argument | Result |
| --- | --- | --- |
| `Info` | null | A map with `armed`, `online`, `generation`, six host-supplied strings, `transmitting`, and `tx_error`. The strings and generation are available while online. |
| `Send` | map with `generation` and `data` (a blob) | Queues 1–16384 bytes to the host. Returns EAGAIN while a send is pending. Poll Info for completion and its error. |
| `Receive` | map with `generation` | Returns the next USB packet as a blob (up to 1024 bytes, depending on USB speed). If no data is ready, queues one read and returns EAGAIN; retry to collect the result. |

Use the online generation from Info for every transfer. An offline transport
returns ENOTCONN; an online transport rejects an earlier generation with ESTALE.
Use one local consumer: the protocol payload is application-defined and the host
strings do not authenticate the host. AOA 2.0 HID, audio and combined ADB
compositions are outside this interface.
