# Wallpaper service security

`wallpaperd` accepts IPCBUS calls only when the kernel stamped a host UID of
zero, a positive caller tgid, and a nonzero bus. The request payload contains
no identity field; IDs are CAS generations only. The State property and Events
channel are created read-only and the SetPreset method is mode `0100`.

The current kernel IPCBUS stamp has no trusted shell or Settings role. Stage 1
therefore treats host UID 0 as the administrator boundary and does not claim
that an ordinary root App is a separate principal. The three App-principal
assertions are deferred to appuid A5, which must provide a kernel-stamped
principal and a wallpaperd authorization contract; an appuid merge alone does
not change this root-bus fixture. Payload fields cannot satisfy the deferred
checks.

The service publication itself remains protected by esysmgr's trusted
`service` unit and `bus-own` reservation. No caller supplied path, UID, PID,
seat, or role is used for authorization.
