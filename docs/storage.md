# Removable storage

`storaged` owns `/media` mount targets and publishes removable volumes on
`/system/storage`. The first in-tree client is the generic `busctl` tool,
which can call the service from a desktop session. The seat account,
`session-app`, belongs to the `storage` group (GID 1000), so calls keep the
seat user's credentials.

Removable media that is not write protected is mounted writable by default;
the `ro` option turns that off. Media that cannot be written without repair,
such as a FAT volume removed without being unmounted, is mounted read-only
and left untouched. Passing `rw` asks for the repair, and fails rather than
falling back to read-only.

`mount-manager` remains the separate privileged broker for manually selected
filesystems and RAM disks. It does not own or proxy `storaged` mounts, and the
two services do not share mount records.

`storaged_t` is a separate MAC domain with IPCBUS access to the block inventory,
block events, and its own service. The kernel has no narrower capability that
separates mount operations from block control, so the service currently holds
`SYS_ADMIN`. Its filesystem rules still target generic `file_t` objects and do
not confine mount or file access to `/media`.

Mount ownership is kept in memory. If `storaged` restarts while the system is
running, it adopts existing `/media` mounts as root-owned because the original
owner IDs are not persisted. Nonroot callers cannot unmount those adopted
mounts. A machine reboot removes the kernel mounts, so they are not restored
across reboot.
