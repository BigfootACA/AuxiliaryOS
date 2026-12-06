# UFS staged write policy

The Qualcomm UFS read-only firewall remains closed until the one-shot S11
window is opened.  The legacy `qcom_ufs_readonly_open_window()` entry point is
disabled, so pre-S11 userdata, GPT, and `auxos_meta` windows cannot bypass the
staged policy.  Every WRITE(10)/WRITE(16) must stay inside one approved
userdata staging range; SYNCHRONIZE CACHE is the only other write-side command
allowed.  UNMAP, WRITE SAME, FORMAT, and every RPMB mutation remain forbidden.

## S11 GPT transaction window

The installation service's host interface calls
`qcom_ufs_readonly_open_s11_window()` after the S10 verifier has published
`FS_VERIFIED`.  `target_lun` selects one canonical LUN, the `userdata` GPT name
must occur exactly once across all LUs, and the entry must describe the current
tail.  The handle binds that LUN's disk sequence, sector size, and partition
geometry.  It may list at most `QCOM_UFS_S11_MAX_RANGES` staging ranges:

* `new_end` and `old_end` describe the shrink tail `[new_end, old_end)`;
* `ranges[]` lists every staging range, including both pages of the staging
  record A/B pair, both S7 header pages, both S12 extension pages, and the
  bounded v7 AUXJ A/B areas.

The kernel requires every listed range to be non-empty, aligned to the device
logical block size, non-overlapping, wholly inside the tail, and free of every
other GPT partition, denied or not.  `old_end` must equal the userdata entry's
end and `new_end` must be inside that entry.  The admitted ranges are only the
caller's staging ranges.  A command must be wholly inside one range, so a
request in the tail gap, a GPT LBA, or a range crossing a boundary is `EROFS`.
The API selects the whole disk carrying `target_lun` and rejects mismatches or
duplicate names on another LUN.

The service receives an opaque handle bound to root, target, stage, generation
and transaction token.  Only that handle closes the window.  Open, close and
all queue/issue/complete transitions share the SCSI host lock.  If close finds
commands in flight, it stops the firewall and rejects new queue operations but
retains ranges until completion; only then are ranges freed and the handle
invalidated.  Closing clears the admission window; a later write to a formerly
admitted LBA is rejected.
