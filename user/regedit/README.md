Offline hive editing
====================

Registry and BCD edits stay in memory until save replaces the source file.
If hivex fails during a mutation, saving that model returns EIO because hivex
may already have removed old data. Reopen the file before editing again;
unsaved changes must be reapplied. A successfully rolled-back BCD creation
and a rejected registry import preserve earlier pending edits.

BCD object setters prepare string and GUID-list encodings before creating an
element, then roll back a new node if its payload cannot be written. Use these
setters for creation; the lower-level create-element API exposes an intermediate
value. Failed preparation preserves prior pending edits.

Registry import uses a private snapshot in TMPDIR (default /tmp). Set TMPDIR
to a writable work directory with space for the hive. The source directory
may be read-only during editing and dry-run import. Replacing the source
on a real save still requires write access to its directory.
