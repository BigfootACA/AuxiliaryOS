`userdata-resize` changes the tail of an offline F2FS userdata partition.
It requires root, the libpartmgr manager, and a software default-key
mapping for the selected partition. Unmount the filesystem before running
the command. Create a mode 0700 journal directory on persistent storage
outside userdata.

```
userdata-resize DISK DISK-OBJECT PARTITION-OBJECT JOURNAL-DIR GPT-NUMBER BLOCKS
```

`DISK` is the whole block device. Both object arguments are paths under
`/kernel/block`. `GPT-NUMBER` starts at one, and `BLOCKS` counts 4 KiB F2FS
blocks. The target must align to an F2FS section. Growth uses the existing
SIT, NAT and SSA regions. A target that would move the main area returns
`ENOTSUP`.

After an interrupted operation, run the same command with the same journal
directory and target. If the mapping has disappeared after reboot, restore
it using the original key and unchanged sector and DUN parameters first.
If the command returns `EUCLEAN`, retain the intent file for offline GPT and
F2FS inspection. It contains no key material.

The command checks both GPT copies and remounts F2FS read-only to verify
the resulting geometry and checkpoint. The image tests run `fsck.f2fs`
and compare file hashes independently.
