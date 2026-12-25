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
- For each central-directory entry in order: little-endian uint32 ASCII
  filename length, uint32 Unix external attributes, uint64 uncompressed
  size, exact ASCII filename, and 32-byte SHA-256 of uncompressed content.

This includes the manifest, directories and every content entry. Normal
archive structure, size, type and path checks also apply. Unrecognized or
invalid signature comments fail even in developer mode. A root-controlled
boolean `/developer` explicitly permits packages without a comment; it
defaults to false. Removing a key prevents subsequent installs and launches
under that key. Launch also compares the installed archive to its indexed
hash. Existing unsigned installations require signing or explicit developer
policy before they can launch.

A signed package may declare `tzdata.entry` as a directory of TZif files.
pkgd permits one such package, copies that directory from the immutable archive
to `/var/lib/auxiliaryos/tzdata/` and publishes it as the `zoneinfo` symlink;
libc searches that overlay for zone names when `TZDIR` is unset. Installation,
replacement and removal update the copy and symlink from the package index.
Before using or refreshing the overlay, pkgd reauthenticates the stored archive
and compares its signer, digest and manifest with the committed index entry.

Only the bounded central-directory and content processing needed for the
signature transcript precedes authentication. Full archive consistency,
manifest, XML and desktop parsing follows authentication. Entry names must
be ASCII, including packages admitted by developer policy.

The index binds each ID to its signing key ID and retains the highest
installed version code after removal. The history and package records share
the index transaction and rollback. Replacing a publisher or installing below
the retained version floor requires a root Install request with boolean
`override: true` (`pkg install --override PATH`). Root without that flag follows
the same checks. An override preserves the highest version floor. Unsigned
packages have an empty signer; changing to or from signed packages also needs
the override. Changing a key's PEM under the same ID is a root policy decision.

Root can administer packages. Other callers require root-granted boolean
`/installers/UID` and interactive confirmation to install or remove; replacing
or removing another user's package is denied. Launch, Stop and Clear require
the indexed owner UID or root. List and Enumerate show only the caller's
packages, with root seeing all. Register and Unregister remain root-only.
These decisions use credentials supplied by ipcbus, never payload fields.

For Car outputs the trusted system broker can call `/system/pkgd
CheckDrivingActivity` with the resolved `id`, `activity`, installed archive
`sha256`, target `seat` and `output`. The caller must be root. Its optional
`state` map is a fresh snapshot from the trusted driving provider. Only an
active, connected, unrevoked, unrestricted `parked` sample for the target
seat and output admits an ordinary exported activity. Moving, missing or
malformed state requires both a signed manifest candidate and a boolean true
at `/car/allow/<sha256>/<activity>` in the private `security/pkgd` namespace.
An explicitly inactive, disconnected, revoked, restricted or target-mismatched
parked sample is denied before that approval is consulted.
Both paths verify the current archive. Changing its contents requires new
approval; a superseded digest returns `ESTALE`.

For example, root can approve the reviewed archive and later revoke it with:

    confctl --ns security/pkgd set "/car/allow/$sha256/$activity" true
    confctl --ns security/pkgd unset "/car/allow/$sha256/$activity"

Success is a point-in-time decision, not a launch grant. The broker must
source the snapshot itself, never forward an app's fields, and recheck on
provider loss or any change to the package, target or driving state. Normal
ownership, permission and placement checks still apply.

Removing a package stops its running instances before the store is changed.
An override Install that changes the publisher does the same before replacing
the package. A Launch that races with either approval cannot survive it.

Every package, including one installed by root, has a separate persistent
runtime UID/GID in the reserved range 100000 through 199999. Do not allocate
human or system accounts in that range. History retains the allocation after
removal; identities are never reused for another package. The child drops all
supplementary groups and changes UID/GID before confd registers it or any
package content executes. Its private app namespace inherits only system
configuration. App UIDs cannot be installers, even if accidentally granted
that role, and cannot use the human owner's Install, Remove or Clear rights.
Apphost starts with no new privileges, an empty environment and default
SIGPIPE handling.

A package whose archive digest is in the system image's inventory may name
`X-AuxiliaryOS-Identity=session` in its desktop file. Its processes then get
the principal of the desktop session's apps (`gui_session_app_principal`, which
desktop-shell uses too) in place of the runtime UID. The claim is refused for
any other package, both when it is installed and at each launch, after the
stored archive was verified again; no caller names a UID and none is stored.
The runtime UID remains the package's identity: it owns the confd namespace
and the data directory. Since the user is shared:

- PR_AUX_SET_APP_IDENTITY separates the package from the user's other apps for
  ptrace, process memory and signals. It needs the service role pkgd holds; a
  launch without it fails.
- confd authorizes an application namespace and its saved state by the process
  pkgd registered, not by UID. RegisterClient's `owner` names the namespace's
  owner and is accepted from root only.
- pkgd takes a sender with that UID for a package only when it is the process
  it launched itself and has not reaped. Its children and all other processes
  of that user are ordinary callers.
- Processes are ended through the package's cgroup. The sweep by UID accepts
  runtime UIDs only.
- An application launched into its launcher's cgroup outlives pkgd. Before it
  runs, pkgd writes a record under /run/pkgd (root only) with the boot ID, the
  cgroup and its inode, and the leader's pid and start time. A restarted pkgd
  takes the application back, and can stop it, only when the boot ID and the
  inode match; cgroup inodes are not reused within a boot. A record it cannot
  read is logged and kept. That user's processes in the cgroup it names, or in
  every application cgroup of the sessions when it cannot tell which, then
  belong to an unknown package and get EACCES. The channel for launch arguments
  is lost: a `singleTop` or `singleTask` activity comes to the front on the next
  launch on its display, and a launch with arguments gets EBUSY.
- Not separated from the user's other apps: SysV shared memory, files owned by
  that UID, scheduling and resource limits, and pty slaves.

Launch is for root and the owner of a package. A package from the image that
was granted `aux.permission.launch` may also launch another one from the image,
if the activity is exported, asks for no permission and is in the launcher, so
that the user could open it as well. The target runs with its own identity; the
caller chooses no UID, environment or command line. It may pass an array of the
options that the target declares in `launchArguments`, each once, with a value of
the declared type; anything else is EINVAL. Root and the owner pass any data.
The application opens on the display of the session its caller is in, else on
display 0. Launch takes another `display` from root only, EACCES from others. An
argument that the activity declares with the type `display` counts as that
`display`, whoever passes it: pkgd reads it before it starts anything, as only pkgd
knows the caller. An activity that takes both `-d` and `--display` declares both, as
pkgd cannot tell that an option it was not told of is for the display. A wrong
number, two displays or an abbreviation such as `--disp` is EINVAL, and one that is not
there is ENODEV; none of them falls back to the display of the caller. A running
application is never handed a launch on another display: `singleTop` starts a new
process there, `singleTask` gets EBUSY.

A caller with the session user's UID passes the check of `aux.permission.launch`
only as the package that pkgd's own launch record gives for its process. The UID
itself is granted nothing.

QuerySession, for root, tells the portal the package and display of a process, and
whether the package may ask for files to change. That needs
`aux.permission.portal.files.write`, which only packages from the image named in
privapp-permissions are granted; EACCES without it, never a read-only file. The
user agrees to each file in a secure-input dialog. The package gets one read-write
descriptor of a regular file and the file's name, no path and no directory. The
file is opened as the session's user, below /run, /tmp, /data, /home, /mnt or
/media only, without following a link; a new one with O_EXCL, an existing one
without cutting it. It is opened before the user is asked, so the answer is about
the descriptor that is then handed over, whatever its name refers to by then. The
dialog shows the directory and the name, with control, invisible and bidirectional
characters written out. Without a yes a file made for the question is removed, if
the name still leads to it and it is empty; the same when the answer cannot be
delivered. A caller that dies after the answer was sent, before it takes the
descriptor, leaves the empty file. No URI is made for it.

`aux.permission.portal.files.write` binds only a package that runs as a UID of its
own. A package with the session identity opens files as the user it runs as: the
portal does not ask pkgd about it, and the permission takes nothing from it.

An activity's `window.fullscreen` is refused in the same way for a package
that is not from the image: a frameless window over the whole output could pose
as the lock screen or a system dialog. This covers the declaration only; the
window manager accepts ShowFullscreen from any app for its own foreground
window. `window.noKeyboardFocus` only gives input up and is open to all.

desktopd's StartActivity handler takes the runtime UID from the ipcbus
sender credential and asks the root-only QueryIdentity method to map it to
the package. The reply carries committed permission grants, not manifest
requests. Until the F18 grant writer exists that list is empty, so protected
activities fail closed instead of treating a declaration as an approval.

The package service keeps `/var/lib/auxiliaryos/app-data` root-owned with mode
0711. Each installed package has a directory named by its ID, owned by its
runtime UID/GID with mode 0700; `files` and `cache` use the same ownership and
mode. An existing package-data directory is never repaired or chowned when its
owner or mode is wrong, and symlinks are rejected. Clear removes the contents
while retaining the package directory; Remove deletes the package directory.
Data created for an install is removed again if the package index transaction
fails. Runtime IDs remain reserved in history after removal, so a later install
of the same ID gets the same UID but a newly created data directory.

A package of the system image never gets the UID of a package that was
installed under its ID. That one's history entry, data directory and settings
become `displaced-<UID>`, which no package can use as its ID, and the system
package starts with a new UID and without data. The data is kept for the user
and is not removed by the service. The other way around the installation fails,
as it would hand out what the system package stored.

An application the image had as a program and now has as a package, or the other
way around, keeps its settings: they are handed over if their owner is root, has
a UID of the image's programs, or has one the history gives to a system package.
Those of any other owner become `displaced-<UID>` too.

The Lua host exposes base, table, string, utf8 and coroutine libraries, with
file loading disabled. It has no io, os, package, debug or native module
loader. Restricted scripts can call only the GUI host's registered app APIs;
the generic script backend's ipcbus, filesystem, process and system APIs are
denied. This restriction is set before initializing Lua. Manifest service and
receiver entries are validated metadata; pkgd currently does not start or
dispatch them. They grant no ipcbus authority. Any future executor must use
the same app identity and service-side authorization; manifest permissions
are not an enforced bus permission policy today.

A nonblocking admission guard serializes package/index mutations. During
approval, List, Enumerate, Launch and Stop remain available while competing
mutations return EBUSY. The outer request retains its cancellation state.
Approval shows the signing key ID (or unsigned), archive hash and version.
The daemon claims its bus property before recovery so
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
resources. Launch reads the root-managed installed archive directly and does
not consume those slots. Trusted-store filesystem operations have no deadline.
Clear stops the app and iterates over its data tree without the archive's
entry-count or path-depth limits; symlinks are removed without traversal.
It also makes the app's own confd namespace anew and drops its saved states.
A namespace an administrator set read-only keeps its settings, and the reply
says so with `settingsKept: true`; whoever shows the result tells the user. Permission
decisions are kept in pkgd's namespace and stay as they are.

## Built-in applications

The read-only system image supplies native application records alongside each
application. pkgd reserves those IDs against package installation and lists them
in Enumerate. esysmgr and pkgd link the same records: the request and prepare
reply name only an ID, never an executable, UID, or group chosen by a caller.
esysmgr launches the recorded KIFS executable in the display's per-instance
apps cgroup with no capabilities and no-new-privileges.

Built-in UIDs 200000–200999 are separate from the persistent package allocator
(100000–199999). Settings uses UID/GID 200000 and the Bluetooth control group
10001 to read State and operate the adapter and pairing UI. This group grants
no access to bond secrets, the kernel HCI bus, or ConnectProfile. Other app
IDs must have an installed package record to launch.

A desktop session that runs as root does not use these records: its shell
starts the image's own applications, Settings too, as the session's application
user 989 with only the capabilities and groups their desktop entries name.
