/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_e[]={
	{
		"base32","[OPTION]... [FILE]","Encode or decode Base32 data.",
		"  -d, --decode             decode data\n"
		"  -i, --ignore-garbage     ignore non-alphabet bytes while decoding\n"
		"  -w, --wrap=COLS          wrap encoded lines after COLS characters\n",
		"The default wrap width is 76; use 0 to disable wrapping. With no FILE, or\n"
		"when FILE is -, read standard input."
	},{
		"cksum","[OPTION]... [FILE]...","Print POSIX CRC checksums and byte counts.",
		"  -a, --algorithm=crc      select the POSIX CRC algorithm\n"
		"      --untagged           use the traditional untagged output form\n",
		"With no FILE, or when FILE is -, read standard input."
	},{
		"dir","[OPTION]... [FILE]...","List directory contents in columns.",
		"  -a, --all                include entries starting with .\n"
		"  -A, --almost-all         omit only . and ..\n"
		"  -l                       use a long listing format\n"
		"  -1                       list one file per line\n"
		"  -C                       list entries by columns\n"
		"  -F, --classify           append file type indicators\n"
		"  -R, --recursive          list subdirectories recursively\n"
		"  -r, --reverse            reverse the selected sort order\n"
		"  -S                       sort by file size\n"
		"  -t                       sort by modification time\n"
		"  -w, --width=COLS         set output width\n",
		"This applet uses the ls option set and selects column output by default."
	},{
		"du","[OPTION]... [FILE]...","Summarize file and directory disk usage.",
		"  -0, --null               end each output record with NUL\n"
		"  -a, --all                write counts for files as well as directories\n"
		"  -A, --apparent-size      use apparent sizes instead of allocated blocks\n"
		"  -B, --block-size=SIZE    scale sizes by SIZE bytes\n"
		"  -b, --bytes              equivalent to --apparent-size --block-size=1\n"
		"  -c, --total              print a grand total\n"
		"  -d, --max-depth=N        print entries at depth N or less\n"
		"  -h, --human-readable     print powers of 1024 with unit suffixes\n"
		"      --inodes             count inodes instead of bytes\n"
		"  -k                       use 1024-byte blocks\n"
		"  -m                       use 1048576-byte blocks\n"
		"  -s, --summarize          print one total per argument\n"
		"  -S, --separate-dirs      exclude subdirectory sizes from parents\n"
		"      --si                 use human-readable powers of 1000\n"
		"  -x, --one-file-system    do not descend onto another device\n",
		"FILE defaults to the current directory. Symbolic links are measured but not\n"
		"followed. Allocated sizes use st_blocks in Linux-compatible 512-byte units."
	},{
		"expand","[OPTION]... [FILE]...","Convert input tabs to spaces.",
		"  -i, --initial            convert only leading tabs\n"
		"  -t, --tabs=LIST          use comma-separated tab positions or /N repeats\n",
		"The default tab interval is 8. With no FILE, or when FILE is -, read standard input."
	},{
		"factor","NUMBER...","Print the prime factors of positive integers.",NULL,
		"Each line contains NUMBER followed by its prime factors in ascending order."
	},{
		"groups","[USERNAME]...","Print group memberships.",NULL,
		"With no USERNAME, print memberships for the current process."
	},{
		"hostid","","Print the numeric host identifier in hexadecimal.",NULL,
		"The identifier is read from /etc/hostid when that four-byte file exists."
	},{
		"hostname","[OPTION]... [NAME]","Print or set the host's name.",
		"  -d, --domain             print what follows the first dot\n"
		"  -f, --fqdn, --long       print the whole name\n"
		"  -s, --short              print what comes before the first dot\n"
		"  -F, --file=FILE          set the name from the first line of FILE that\n"
		"                           is neither blank nor a comment\n",
		"With NAME or -F, set the name, which only root may do; otherwise print it."
	},{
		"hwclock","[OPTION]...","Read or write the battery-backed realtime clock.",
		"  -f, --rtc=FILE           use FILE for the realtime clock\n"
		"  -r, --show               print the realtime clock (the default)\n"
		"  -w, --systohc            store the system time in the realtime clock\n"
		"  -s, --hctosys            read the realtime clock after boot\n"
		"  -u, --utc                interpret the clock as UTC (the default)\n"
		"  -l, --localtime          interpret the clock as local time\n"
		"      --verbose            print the time while storing it\n"
		"      --version            output version information and exit\n",
		"The kernel keeps the system clock anchored to the hardware clock."
	},{
		"id","[OPTION]... [USER]...","Print user and group information.",
		"  -g, --group              print only the group ID\n"
		"  -G, --groups             print all group IDs\n"
		"  -n, --name               print names instead of numeric IDs\n"
		"  -r, --real               select real IDs\n"
		"  -u, --user               print only the user ID\n"
		"  -z, --zero               delimit selected IDs with NUL\n",
		"Accounts are resolved through /etc/passwd. With no USER, report the current account."
	},{
		"join","[OPTION]... FILE1 FILE2","Join lines from two sorted files on a common field.",
		"  -1 FIELD                 join on FIELD of FILE1\n"
		"  -2 FIELD                 join on FIELD of FILE2\n"
		"  -a FILENO                also print unpairable lines from FILENO\n"
		"  -i, --ignore-case        compare fields without case distinctions\n"
		"  -j FIELD                 equivalent to -1 FIELD -2 FIELD\n"
		"  -t CHAR                  use CHAR as input and output field separator\n"
		"  -v FILENO                print only unpairable lines from FILENO\n"
		"  -z, --zero-terminated    use NUL-terminated records\n"
		"      --header             treat the first line as a header\n",
		"Fields are numbered from 1. Without -t, runs of blanks separate fields. One\n"
		"input may be -, denoting standard input. Duplicate keys produce every pair."
	},{
		"logname","","Print the login name.",NULL,
		"LOGNAME is used when set; otherwise the account is resolved through /etc/passwd."
	},{
		"nproc","[OPTION]...","Print the number of available processing units.",
		"  -a, --all                print all online processors\n"
		"  -i, --ignore=N           exclude up to N processors\n",
		"The result is always at least 1 and is obtained from /proc/cpuinfo."
	},{
		"pathchk","[OPTION]... NAME...","Check file names for portability problems.",
		"  -p                       check POSIX portable name limits and characters\n"
		"  -P                       reject empty and dash-leading components\n"
		"      --portability        equivalent to -p -P\n",
		"Status is nonzero when any supplied name violates the selected rules."
	},{
		"realpath","[OPTION]... FILE...","Print resolved absolute file names.",
		"  -E, --canonicalize       allow the final component to be missing\n"
		"  -e, --canonicalize-existing\n"
		"                           require every component to exist\n"
		"  -m, --canonicalize-missing\n"
		"                           resolve components lexically\n"
		"  -L, --logical            resolve path components lexically\n"
		"  -P, --physical           resolve symbolic links as encountered\n"
		"  -q, --quiet              suppress path diagnostics\n"
		"  -s, --strip, --no-symlinks\n"
		"                           do not expand symbolic links\n"
		"  -z, --zero               terminate output with NUL\n",
		"The default is physical resolution with a possibly missing final component."
	},{
		"split","[OPTION]... [FILE [PREFIX]]","Split input into output files.",
		"  -a, --suffix-length=N    generate suffixes of length N\n"
		"  -b, --bytes=SIZE         put SIZE bytes in each output file\n"
		"  -d, --numeric-suffixes   use decimal suffixes\n"
		"  -l, --lines=NUMBER       put NUMBER lines in each output file\n"
		"      --additional-suffix=SUFFIX\n"
		"                           append SUFFIX to output names\n"
		"  -x, --hex-suffixes       use hexadecimal suffixes\n"
		"      --verbose            report each output file before opening it\n",
		"FILE defaults to standard input and PREFIX defaults to x. SIZE accepts K, M,\n"
		"and G binary suffixes. The default is 1000 lines per output file."
	},{
		"sum","[OPTION]... [FILE]...","Print a checksum and block count.",
		"  -r                       use the BSD rotating checksum and 1K blocks\n"
		"  -s                       use the System V checksum and 512-byte blocks\n",
		"The BSD algorithm is the default. With no FILE, or when FILE is -, read standard input."
	},{
		"sync","[OPTION] [FILE]...","Synchronize cached writes to storage.",
		"  -d, --data               synchronize file data only\n"
		"  -f, --file-system        synchronize each containing filesystem\n",
		"With no FILE, synchronize all mounted filesystems."
	},{
		"unexpand","[OPTION]... [FILE]...","Convert spaces to tabs.",
		"  -a, --all                convert blanks throughout each line\n"
		"      --first-only         convert only leading blanks\n"
		"  -t, --tabs=LIST          use comma-separated tab positions or /N repeats\n",
		"Leading blanks are converted by default. With no FILE, read standard input."
	},{
		"vdir","[OPTION]... [FILE]...","List directory contents in long format.",
		"  -a, --all                include entries starting with .\n"
		"  -A, --almost-all         omit only . and ..\n"
		"  -l                       use a long listing format\n"
		"  -F, --classify           append file type indicators\n"
		"  -R, --recursive          list subdirectories recursively\n"
		"  -r, --reverse            reverse the selected sort order\n"
		"  -S                       sort by file size\n"
		"  -t                       sort by modification time\n",
		"This applet uses the ls option set and selects long output by default."
	},{
		"whoami","","Print the current effective user name.",NULL,
		"The account name is resolved through /etc/passwd."
	},{0},
};
