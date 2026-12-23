# SSH service

`sshd` implements SSH-2 transport, user authentication, session channels and
SFTP v3. Start it with the esysmgr `sshd` unit, or `sshd -f /etc/sshd.conf`.
The configuration parser rejects unknown settings. Forwarding is disabled.

The transport requires strict KEX and supports Curve25519 with SHA-256,
Ed25519 and RSA SHA-256/512 signatures, ChaCha20-Poly1305 and AES-256-GCM.
SHA-256/512 use AF_ALG; Mbed TLS supplies the other transport primitives.
Monocypher's optional Ed25519 implementation supplies Edwards signatures.
No SSH server implementation is embedded or linked.

Host keys are generated on first start in `/var/lib/sshd`, with directory
mode 0700 and file mode 0600. Mount persistent storage there before starting
the service to retain identity across boots. The private formats are a
32-byte Ed25519 seed and counted RSA integers; they are not OpenSSH key files.
Existing keys with unsafe ownership, modes, links or encodings are rejected.

Accounts come from `/etc/passwd`. Put plain `ssh-ed25519` or `ssh-rsa` public
key lines in the account's `~/.ssh/authorized_keys`. Key options and certificate
keys are unsupported and rejected. Home and SSH directories and the key file
must be owned by root or the account and must not be writable by group/others.
RSA keys must be 2048–4096 bits. Root permits public keys by default.

`PermitRootLogin no` rejects root; `prohibit-password` (the default) permits
only public-key authentication for root; `yes` also permits password
authentication. Once authenticated, root's shell and SFTP sessions have root's
filesystem access.

Password authentication calls confd's secret `Verify` method over ipcbus at
`/users/NAME/password`. An administrator must initialize/unlock the secret
store and provision the password hash through confd. Missing or locked stores
fail authentication. Empty passwords and password changes are unsupported.
The listener admits up to eight unauthenticated workers and three per address,
with early drop above four, and limits bursts per address. Identification has a
ten-second deadline. Each connection permits six failed authentication attempts.

Session channels support shell, exec, PTY modes, resizing, LANG/LC_ environment
variables, signals, separate stderr and exit status. A connection admits eight
session channels; MaxSessions bounds authenticated workers and
MaxSessionsPerUser (sixteen unless configured) bounds them per account. Every
login child uses the authenticated account's UID, primary GID, groups from
`/etc/group`, home directory, login shell and umask 022, with the original
resource limits. Each channel runs in a scope that esysmgr creates and owns;
sshd joins the child before dropping privileges. Cleanup sends HUP and CONT,
allows a short grace period, signals the scope and removes it once empty. Scope
operations go through `/system/esysmgr/sessions`, so sshd never addresses the
kernel cgroup interface. One connection may hold at most eight scopes, and
the listener fails a login rather than leave it unscoped when esysmgr refuses
one; only a missing manager, with sshd itself outside a service cgroup, means
scopes are unavailable. The bus exposes `/system/sshd` Sessions
and a root-only Kill method accepting `{"pid": WORKER_PID}`. Authenticated
workers expose User at `/system/sshd/sessions/WORKER_PID`. The internal root-only
Authenticated method reserves a slot for the calling worker after key/password
verification; its caller PID must match a worker owned by the listener.

A worker does not read the network while the login is unproven: it forks a
child that does the identification, key exchange and authentication, and what
that child is left able to do is small. Before it reads a byte it gives up its
role, clears every capability and the capability bounding set, sets
no_new_privs, and becomes the `sshd` account of `/etc/passwd` (an id of its own,
neither root nor -1) with no supplementary group. The host keys are wiped from
its memory: the worker holds them, makes the server's half of the key exchange,
and answers the child's questions whether an account's key is authorized or its
password right, because the child cannot read either. The child does not hand
the worker a hash to sign, and it does not draw the server's key pair either: it
tells what the peer said (the client's version, both key exchange messages and
the client's public value), and the worker draws a key pair of its own for that
exchange, takes the shared secret itself, makes the hash with the server version
and the host key blob it holds, signs it and derives the keys of the transport.
The child is given the worker's public value, the hash, the signature and the
keys it reads and writes with, and never the secret. The worker's public value is
in the hash and no one but the worker chooses it, so the hash is fresh for every
connection: a login that a peer signed for the session of an earlier connection
to this host, recorded whole and sent again by a child that says the same
exchange, hashes to another session and is refused, and so is a recorded login
that a peer signed for another server's session, whose host key was another. The
worker makes two exchanges per connection at the most: the one that comes first,
whose hash is the session id the account's proof must be signed for, and one more
for a client that asks for the key exchange again before it proves its account,
which is no session id; a third is refused. What a child that is taken over still
has is an oracle of a narrower kind, not none: it chooses the client's version,
the two lists and the client's public value, and gets the host key's signature
over the hash of that exchange with the worker's own value in it, twice. That is
a server's signature over a session with a client of the child's making, and the
proof of a login is the client's own signature over the worker's hash. A child
that relays a real client to the worker is what the protocol calls a relay: the
client signs the session it is in, which is that client's own login, and the
child, which carries the traffic of the connection it serves, reads it. The
separation does not defend a connection against the child that serves it. A
signature and a question are
limited in number and in size; the request that proves the account is at most
16 KiB, which is the size the worker reads and parses, not the 256 KiB of a
transport packet. Every read and write of the worker for the child ends when the
time for the login does, whatever the bytes in between: a child that sends one
byte at a time gets no more time for a request than a child that sends none,
and a SIGTERM to the worker ends it between two of them.

The worker checks the request that succeeded again with the account's own
credentials, and only for the session id that is the hash it made and signed for
that connection and a login that was not confirmed before. The ciphers the child
hands over must be the two it named when it had the exchange made, and the packet
counters and the key epoch of that state at least what a login has, one packet
taken and one sent under the keys of the last exchange (the counters start from 0
at every exchange, so a client that asks for one after its service request has
exactly that): the worker cannot see the packets, so it holds the child to those
floors and no further.
Once the login is confirmed the socket is the worker's alone: the child's whole
process group, or scope, is killed, and a second confirm is refused. A session of
a user other than root runs after the worker has dropped the admin grant (its
role stays `service sshd` and `/proc/PID/status` shows `AuxGrant: none`), or, in
a worker that has a role of its own, admin or manager, because no service manager
gave it one, has become role none (`aux_drop_admin_for_user`, which the ktest unit
probes `test-role-ipc-drop` and `-keep` run). A root session keeps what the worker
holds for the connection, since each shell asks for admin again.

This is a narrowing, no sandbox. The child still parses network bytes, as an
unprivileged user with no key; a flaw there gets that user, the socket to the
worker and the answers the worker gives, not the grant. The worker still parses
what the child forwards, and that is a second parser in the process that holds
the grant and the host keys: the USERAUTH_REQUEST it checks again (an account
name, a public key and its signature, or a password), the key and the password
questions, and the fields of the exchange it hashes. That parser is the same
bounds-checked buffer reader as the child's, takes at most 16 KiB for a request
and a few hundred bytes for a name or a password, and is tested against every
cut, changed and lengthened form of a good request and a set of malformed ones.
A flaw in it is a flaw in the worker, with the grant: this is no full privilege
separation, which would keep the parsing of those fields out of the process that
holds the grant, and it is not claimed. A worker's answers are only as good as
that parsing. The proof of a login is the client's own signature over the
worker's hash, checked by the worker against the account's keys. Under the
esysmgr service the child waits to be put in a session scope of its own before
it reads a byte, and the whole scope is killed when the login is confirmed or
fails, with the service manager's guarded kill, so a process that left the
process group with `setsid` goes with it, and so does one that forks while the
kill goes round (`sshd --selftest-scope` checks both under the service). Without
a service manager there is no scope: a process that left the group is not
reached by the group kill, and runs on as the `sshd` account with no more than
the child had.

Standalone sshd has no session scopes. SSH signals target the child process
group. Logout sends HUP and CONT, waits up to 100 ms, then sends KILL to that
group. Processes that detach with `setsid` can remain running. Their owner
must stop them; use the esysmgr service when logout must clean up descendants.
`openssh.py --standalone` checks this lifetime boundary.

The self tests, `sshd --selftest`, `--selftest-child` and `--selftest-scope`, are
root's (`--test` is `--selftest`). They write
the accounts and keys they test with below `/tmp/sshd-selftest`, a directory that
only root may change (one that anyone else made, or a link, is refused), and they
replace the files there without writing through a link. Run by anyone else they
say so and end before they touch a file.

SFTP supports versions 2 and 3, regular file and directory operations, symbolic links, attributes,
posix-rename and fsync. Ownership and timestamp changes currently return failure.
Copying file contents with modern scp
or sftp is supported; preserving timestamps is unsupported.
SYMLINK uses OpenSSH's historical target/link ordering. RekeyLimit sets the byte
threshold per direction (default 1073741824); the inbound rekey queue has a
separate bound covering all channel windows and protocol overhead.

SFTP runs as the authenticated account, so absolute paths and links are allowed
where the kernel's ownership and mode checks permit access. An absolute
`ChrootDirectory` optionally confines the SFTP subsystem to that directory;
absolute and relative paths then both start there. Confined lookups reject
`..`, open every parent component relative to an `O_PATH` directory descriptor
with `O_NOFOLLOW`, and require both rename operands to resolve under the same
root. Symlinks are not followed in confined mode; the shell and exec session
types are not chrooted.

Run `sshd --selftest` inside the OS for protocol and cryptographic checks.
On the build host, run the OpenSSH/QEMU integration test through aux-slot:

```
AUX_SLOTS=3 aux-slot sudo -u bigfoot sh -c \
  'cd WORKTREE && O=WORKTREE/build-codex python3 user/sshd/tests/openssh.py'
```

It needs QEMU with KVM, dtc, cpio, OpenSSH clients, and Python Paramiko 4 or
later. All fixtures, keys, console logs and QEMU artifacts stay below O.
The default kernel suite gates `--service` and `--standalone`; set
`SSH_TEST_PYTHON` when Paramiko is installed in a virtual environment.
Pass `--service` to test login through the default esysmgr service and built-in
configuration instead of the shell-driven test configuration.
