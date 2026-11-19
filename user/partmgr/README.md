# partmgr

`partmgr` is a root-only, non-interactive partition-table command. It stages
all GPT and MBR changes in memory and commits them only after validation.
`--dry-run` validates the complete transaction without writing it.
`--degraded` explicitly permits
inspection of one surviving GPT copy; `--repair=primary|backup` selects the
source copy before a repair commit. Without `--degraded`, invalid or divergent
copies retain the strict `EILSEQ` behavior.

The command reports entries as text by default or as JSON with `--json`. Use
`--new`, `--delete`, `--set-name`, `--set-type`, `--set-guid`,
`--set-attributes`, `--resize`, `--move`, and `--alignment` for scripted GPT
edits. Use `--mbr` with disks or images containing an MBR. Use
`--create GUID --replace-mbr` to replace an existing partitioned MBR.
Hybrid tables can be inspected and are read-only.

A live commit takes an exclusive block claim before writing and rejects
mounted or claimed partitions with `EBUSY`. The manager holds an advisory
`flock` on the whole-disk device node while it is open so other tools can
coordinate. It rescans automatically and restores the old table if
Rescan fails. The optional `--block-path` checks the block object's identity.

The reusable `user/libpartmgr/manager.h` interface owns the same transaction,
rollback, Rescan, and busy-partition behavior for other callers. Its borrowed
GPT or MBR model is modified in memory, then passed to
`partmgr_manager_commit()` or discarded with `partmgr_manager_rollback()`.
The installer can pass its verified allowlist to
`partmgr_manager_commit_authorized()` for inactive install targets.
