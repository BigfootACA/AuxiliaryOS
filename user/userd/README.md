The catalog is the offline storage layer for a single managed seat. It is
linked into ktests only. It does not log anyone in, issue credentials, write
passwd entries or change the running desktop. A READY catalog entry names a
data owner; it does not say that a session is active.

The caller is a single, serialized root writer. Supply already verified
directory descriptors for /var/lib/auxiliaryos and /home. Both must be on
the intended managed storage, with no managed sessions running. Provision a
fresh dedicated store and reserve UID/GID 30001..38192 across all login
sources, services and existing storage before use. Never supply an existing
ordinary login's home or use this as an importer. The default tmpfs is only
appropriate for a deliberately ephemeral test. Currently no production
service selects or attests these directories.

Explicit initialization creates two new directories, both named users. An
existing directory is never initialized in place. Metadata is root-only;
the homes parent permits traversal but not listing. Its private instance
identifier must match the catalog. Labels do not participate in paths or
authorization. Serial d owns /home/users/<d> as UID and GID 30000+d, mode
0700; a work domain has its own serial. There is no relationship between
these UIDs and pkgd's runtime UIDs.

The bounded version-one catalog contains the high-water mark, revision and
pending create/delete intent. Validate it and the home identities on every
open. Publish each revision by syncing a mode-0600 temporary file, renaming
within the metadata directory and syncing that directory. A failed commit
can be indeterminate: reopen and inspect the durable revision before
retrying. The caller must also reopen after an interrupted home operation.
Do not replace a missing, damaged or mismatched store with an empty catalog.
Partial initialization requires offline recovery of the matched pair. The
checksum detects accidental corruption, not malicious rollback of storage.

Removal currently accepts empty homes. It never follows user-controlled
entries to erase data. A nonempty home stays under deletion intent until its
data has been evacuated offline; re-opening then completes removal. This is
not yet a general recursive purge, and the storage API must not be exposed
as an online Remove endpoint. A production Switch also requires a verified
empty old scope, private mount/IPC views and fenced desktop I/O.
