# auxfs device provider

`auxfs` is started with the raw `exec:` stream as its standard input and
output. It sends the provider `HELLO` frame, validates the host `HELLO_REPLY`
and `FILES` frame, then verifies `AUXINSTALL1.manifest` before requesting the
FUSE mount. The only accepted mount point is `/run/auxinstall/files`.

The non-root daemon connects to the abstract Unix endpoint
`auxinstall.mount.v1` and sends `{"v":1,"op":"mount"}` followed by a
newline. The root `auxinstall` service opens `/dev/fuse`, attaches the fixed
read-only mount with `ro,nosuid,nodev,noexec`, and returns the FUSE descriptor
with `SCM_RIGHTS`. The daemon keeps the control connection open for the
mount lifetime; closing it causes the service to detach the mount. `auxfs`
does not open `/dev/fuse` or call `mount(2)` itself.

The daemon implements the Linux FUSE protocol on the descriptor supplied by
the service. The root contains the manifest and the artifact names from the
verified manifest. Names are single ASCII components no longer than 255 bytes; empty
names, separators, dot components, control bytes and names outside the signed
manifest are rejected. The mount is read-only and uses `nodev`, `nosuid` and
`noexec`.

The root-owned auxinstall service starts the provider child. A non-root
invocation of `auxfs` is only a provider-stream relay and does not open the
provider or trust store.

Plain artifacts are read through provider `OPEN`, `READ` and `CLOSE`;
manifest verification does not read non-manifest artifact data. A plain file
without an `AUXHTREE1` reference must be at most 1 MiB and is read and hashed
completely on its first actual data read. A hash-tree file is loaded and
checked on its first data read, then only the affected complete leaves are
fetched and authenticated. Chunked artifacts authenticate only the requested
encrypted chunks. A provider short read, EOF, timeout, disconnect, or other
transport failure returns `EIO` and leaves the provider dead. An AEAD tag
failure, cipher digest mismatch, or hash-tree root/leaf validation failure
returns `EBADMSG`; the installer must journal that failure and abort the
transaction without retrying or resuming the same artifact.

Chunked artifacts use the content key unwrapped from the manifest and the
`auxinstall` ChaCha20-Poly1305 implementation. Each requested chunk is
authenticated before bytes are copied to the FUSE reply. The root service
opens the install-bound CEK wrapping key and stage2 key from root-owned files
and passes them as inherited descriptors 3 and 4 to the root-owned auxfs
child. Each descriptor contains exactly 32 bytes and then EOF. Auxfs wipes the
wrapping key after content keys are opened and wipes the stage2 key when the
provider exits. The mount proxy relays only the FUSE descriptor and never
exposes key material to the host or shell client. The `--cek-key-fd` and
`--stage2-key-fd` options name those inherited descriptors for the service
child and test fixtures.
Once any content key has been opened, a replacement CEK wrapping key is
rejected; key rotation requires tearing down and remounting auxfs. A read
using an unknown, closed, or file-mismatched handle returns `EBADF`.

Provider EOF and timeout set a permanent dead state. The daemon keeps the
mount request loop alive so subsequent FUSE reads receive `EIO`; it never
retries the failed provider stream. Write, create, remove, rename and metadata
mutation operations receive `EACCES`.

The manifest trust store is `/etc/trust.d`. A key is accepted only as a raw
32-byte file named by its lowercase key id, with a `.pub` suffix accepted for
compatibility. The file must contain no extra bytes. Key lookup and manifest
verification happen before the mount is made visible.
