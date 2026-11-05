pkgd accepts signed ZIP packages by default. Sign with an ECDSA P-256 key:

```sh
python3 utils/sign-package.py package.zip private.pem publisher
```

The tool changes the ZIP comment and prints the public PEM. Provision that
PEM as the string `/keys/publisher` in confd namespace `security/pkgd`, using
a root caller. pkgd creates this persistent namespace with owner 0, mode
0700 and no parents, and refuses policy from a namespace with different
ownership, access or inheritance. Private keys stay with the publisher.
Production images contain no test trust key or enabled developer policy.

The ZIP comment is `AUXPKG1\nKEY_ID\nHEX_DER_SIGNATURE\n`. The signature is
ECDSA with SHA-256 over this binary transcript:

- Eight bytes `AUXPKG1\n`.
- For each central-directory entry in order: little-endian uint32 UTF-8
  filename length, uint32 Unix external attributes, uint64 uncompressed
  size, exact UTF-8 filename, and 32-byte SHA-256 of uncompressed content.

This includes the manifest, directories and every content entry. Normal
archive structure, size, type and path checks also apply. Unrecognized or
invalid signature comments fail even in developer mode. A root-controlled
boolean `/developer` explicitly permits packages without a comment; it
defaults to false. Removing a key prevents subsequent installs and launches
under that key. Launch also compares the installed archive to its indexed
hash. Existing unsigned installations require signing or explicit developer
policy before they can launch.

Root can administer packages. Other callers require root-granted boolean
`/installers/UID` and interactive confirmation to install or remove; replacing
or removing another user's package is denied. Launch, Stop and Clear require
the indexed owner UID or root. List and Enumerate show only the caller's
packages, with root seeing all. Register and Unregister remain root-only.
These decisions use credentials supplied by ipcbus, never payload fields.

A nonblocking admission guard serializes package/index operations, including
reentrant calls while a prompt is pending. A competing operation may return
EBUSY and be retried. The daemon claims its bus property before recovery so
a second instance cannot touch the journal. Existing journal rollback covers
installation failures. Prompts expire after 120 seconds, transport waits after
121 seconds, and closing the requester cancels the outstanding prompt. Service
shutdown also cancels a pending prompt. Configuration calls retain libconf's
bounded timeouts. Archive descriptors are read by an execed helper with a
15-second deadline, including stat and read of regular files backed by an
unresponsive userspace filesystem. The daemon receives bytes only in memory.
Helpers inherit no daemon bus descriptors. Failed helpers are killed and
reaped without a blocking wait. Up to four readers may await kernel cleanup
if a backing filesystem keeps an I/O request uninterruptible; subsequent
snapshot requests return EBUSY until they can be reaped. This bounds helper
resources; it does not impose deadlines on trusted-store filesystem operations.
