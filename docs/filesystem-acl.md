# Filesystem POSIX ACL scope

The ext2, ext3 and ext4 drivers decode existing access and default ACLs
and enforce access ACLs. This is read-only ACL support, not full writable
ext ACL support: setting or removing an ACL is unsupported, chmod cannot
change permission bits while an access ACL needs updating, and creating a
child under a directory with a default ACL is unsupported. These operations
fail rather than silently discard or desynchronize ACLs. Do not use this
implementation as a replacement for Linux's writable ext ACL support.

F2FS is read-only and decodes and enforces existing ACLs. Tmpfs supports
ACL updates and inheritance. Filesystems without ACL support report
`EOPNOTSUPP` for POSIX ACL attributes.

ACL xattrs must follow the Linux tag order: owner, named users, owning
group, named groups, optional mask, and other. Named entries require a mask.
IDs within named-user or named-group entries may be unordered or repeated.
