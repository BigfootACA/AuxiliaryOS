# MTP and PTP gadget

The optional `mtp` and `ptp` USB functions share one Still Image interface
implementation. Select one of them on a system running as a USB peripheral,
for example with `usbctl storage composition mtp`. They can also share a
composition with other functions if the controller has enough endpoints.
The default composition does not include either one.

The `mtpd` system service exports regular files from `/var/lib/mtp`. Create
that directory as root with mode 0700, then place the files that should be
visible to the connected USB host in it. With no export directory, hosts see
no storage. A host does not need credentials once the composition is selected.
The directory must be root-owned and cannot be writable by group or others.
The service excludes symlinks, nested directories, hidden files and names
that cannot be represented by this responder. PTP exports JPEG and PNG;
MTP also exports other file types as undefined format.

The export supports listing, metadata and downloads. Object handles remain
valid for the session and retain the originally opened files. Reopen the
session to refresh the list. Each session scans up to 4,096 entries and
keeps up to 128 files smaller than 4 GiB. Upload, delete, capture, thumbnails,
object events and USB Cancel Transaction are outside this subset. A USB
reset or configuration change closes the session.

The kernel exposes the bulk endpoints to the privileged responder over
IPCBUS at `/kernel/usb/still-image`. The data exchange follows the split
used by Linux FunctionFS: the kernel handles endpoint configuration and the
responder handles the object protocol. It does not implement the FunctionFS
filesystem ABI. The QEMU tests exercise the kernel endpoints with a modeled
controller and the responder with USB containers and files in the guest.
