/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_d[]={
	{
		"df","[OPTION]... [FILE]...",
		"Show information about the file system on which each FILE resides,\n"
		"or all file systems by default.",
		"  -a, --all                  include pseudo, duplicate, inaccessible file systems\n"
		"  -B, --block-size=SIZE      scale sizes by SIZE before printing them\n"
		"  -h, --human-readable       print sizes in powers of 1024\n"
		"  -H, --si                   print sizes in powers of 1000\n"
		"  -i, --inodes               list inode information instead of block usage\n"
		"  -k                         like --block-size=1K\n"
		"  -l, --local                limit listing to local file systems\n"
		"      --no-sync              do not invoke sync before getting usage info\n"
		"      --output[=FIELD_LIST]  use the output format defined by FIELD_LIST,\n"
		"                             or print all fields if FIELD_LIST is omitted\n"
		"  -P, --portability          use the POSIX output format\n"
		"      --sync                 invoke sync before getting usage info\n"
		"      --total                produce a grand total\n"
		"  -t, --type=TYPE            limit listing to file systems of type TYPE\n"
		"  -T, --print-type           print file system type\n"
		"  -x, --exclude-type=TYPE    exclude file systems of type TYPE\n"
		"  -v                         ignored\n"
		"      --version              output version information and exit\n",
		"Display values are in units of the first available SIZE from --block-size,\n"
		"DF_BLOCK_SIZE, BLOCK_SIZE, or BLOCKSIZE. Otherwise, units default to 1024\n"
		"bytes, or 512 if POSIXLY_CORRECT is set.\n\n"
		"SIZE is an integer with an optional K, M, G, T, P, E, Z, Y, R, or Q\n"
		"suffix. KB forms use powers of 1000; K and KiB forms use powers of 1024.\n\n"
		"FIELD_LIST is comma-separated. Valid fields are source, fstype, itotal,\n"
		"iused, iavail, ipcent, size, used, avail, pcent, file, and target."
	},{
		"dd","[OPERAND]...",
		"Copy a file, converting and formatting according to the operands.",
		"  if=FILE                   read from FILE instead of standard input\n"
		"  of=FILE                   write to FILE instead of standard output\n"
		"  ibs=BYTES                 read up to BYTES bytes at a time\n"
		"  obs=BYTES                 write BYTES bytes at a time\n"
		"  bs=BYTES                  read and write BYTES bytes at a time\n"
		"  cbs=BYTES                 conversion block size\n"
		"  count=N                   copy only N input blocks\n"
		"  skip=N                    skip N input blocks\n"
		"  seek=N                    skip N output blocks\n"
		"  iseek=N, oseek=N          aliases for skip and seek\n"
		"  conv=LIST                 sync,noerror,notrunc,excl,fsync,fdatasync,\n"
		"                             sparse,swab,lcase,ucase\n"
		"  iflag=LIST                fullblock,skip_bytes,count_bytes and file flags\n"
		"  oflag=LIST                append and file flags\n"
		"  status=LEVEL              default,none,noxfer,or progress\n",
		"BYTES accepts c, w, b, kB, K, MB, M, GB, G and binary IEC suffixes.\n"
		"A trailing B selects byte units for count, skip, and seek."
	},{
		"dropbox","[-l] [-L N] [-g FILE] [-d FILE]\n"
		"       dropbox -a [-t TYPE] --source FILE\n"
		"       dropbox --submit [-t TYPE] --source FILE\n"
		"       dropbox --service",
		"Store and inspect recent error reports.",
		"  -l, --list               list reports\n"
		"  -L, --limit=N            set the retained report limit\n"
		"  -g, --get=FILE           copy a report to FILE\n"
		"  -d, --delete=FILE        delete a report\n"
		"  -a, --add                add a report to the store\n"
		"      --type=TYPE          bugreport, tombstone, or anr\n"
		"      --source=FILE        source report path\n",
		"Reports are stored under /data/auxiliaryos/dropbox. Only real root may\n"
		"list, read, or delete reports; other users are denied.\n"
		"The store keeps a bounded number of newest reports."
	},{
		"mount","[-hV]\n"
		"       mount -a [options]\n"
		"       mount [options] [--source] SOURCE | [--target] DIRECTORY\n"
		"       mount [options] SOURCE DIRECTORY",
		"Mount a filesystem.",
		"  -a, --all                  mount all filesystems mentioned in fstab\n"
		"  -c, --no-canonicalize      do not canonicalize paths\n"
		"  -f, --fake                 dry run; skip the mount system call\n"
		"  -F, --fork                 fork for each device when used with -a\n"
		"  -T, --fstab=PATH           use PATH instead of /etc/fstab\n"
		"  -i, --internal-only        do not call mount.TYPE helpers\n"
		"  -m, --mkdir[=MODE]         create the target directory if needed\n"
		"  -n, --no-mtab              do not write /etc/mtab\n"
		"      --onlyonce             fail if the filesystem is already mounted\n"
		"  -o, --options=LIST         comma-separated mount options\n"
		"  -O, --test-opts=LIST       limit filesystems selected by -a\n"
		"  -r, --read-only            mount read-only, the same as -o ro\n"
		"  -t, --types=LIST           select filesystem types\n"
		"      --source=SOURCE        explicitly specify the source\n"
		"      --target=TARGET        explicitly specify the mountpoint\n"
		"      --target-prefix=PATH   prefix all mountpoints with PATH\n"
		"  -v, --verbose              report what is being done\n"
		"  -w, --rw, --read-write     mount read-write\n"
		"  -V, --version              output version information and exit\n",
		"A source may be a device path or image exposed as a block device. Common\n"
		"-o flags include ro, rw, nosuid, nodev, noexec, noatime, nodiratime,\n"
		"and nosymfollow."
	},{
		"mountpoint","[-qd] /path/to/directory\n"
		"       mountpoint -x /dev/device",
		"Check whether a directory or file is a mountpoint.",
		"  -q, --quiet                quiet mode; do not print anything\n"
		"      --nofollow             do not follow a symbolic link\n"
		"  -d, --fs-devno             print the filesystem major:minor number\n"
		"  -x, --devno                print a block device major:minor number\n"
		"  -V, --version              output version information and exit\n",
		"Status is 0 for a mountpoint, 32 for an existing non-mountpoint, and 1\n"
		"for an error."
	},{
		"umount","[-hV]\n"
		"       umount -a [options]\n"
		"       umount [options] SOURCE | DIRECTORY",
		"Unmount filesystems.",
		"  -a, --all                  unmount all filesystems\n"
		"  -A, --all-targets          unmount every mountpoint for the device\n"
		"  -c, --no-canonicalize      do not canonicalize paths\n"
		"      --fake                 dry run; skip the unmount system call\n"
		"  -i, --internal-only        do not call umount.TYPE helpers\n"
		"  -n, --no-mtab              do not write /etc/mtab\n"
		"  -O, --test-opts=LIST       limit filesystems selected by -a\n"
		"  -R, --recursive            unmount a target and all its children\n"
		"  -t, --types=LIST           limit filesystem types\n"
		"  -v, --verbose              report what is being done\n"
		"  -q, --quiet                suppress not-mounted diagnostics\n"
		"  -V, --version              output version information and exit\n",
		NULL
	},{0},
};
