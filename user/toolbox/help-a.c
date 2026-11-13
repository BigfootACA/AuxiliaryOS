/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_a[]={
	{
		"arch","","Print the machine architecture.",NULL,NULL
	},{
		"base64","[-di] [-w COLS] [FILE]",
		"Encode or decode Base64 data.",
		"  -d, --decode             decode data\n"
		"  -i, --ignore-garbage     ignore non-alphabet bytes while decoding\n"
		"  -w, --wrap=COLS          wrap encoded lines after COLS characters\n",
		"The default wrap width is 76; use 0 to disable wrapping.  With no FILE,\n"
		"or when FILE is -, read standard input. Decoding accepts newlines; -i also\n"
		"discards other bytes outside the Base64 alphabet."
	},{
		"basename","NAME [SUFFIX]\n"
		"       basename OPTION... NAME...","Strip directory and suffix from NAME.",
		"  -a, --multiple           accept and print multiple NAME operands\n"
		"  -s, --suffix=SUFFIX      remove SUFFIX from every NAME; implies -a\n"
		"  -z, --zero               terminate output records with NUL\n",
		"Trailing slashes and the leading directory are removed.  A matching\n"
		"SUFFIX is then removed.  Use -- before a NAME that begins with -."
	},{
		"bugreport","[-m BYTES] [-t MS] [-o FILE]","Collect system diagnostics into a tar archive.",
		"  -m, --max-size=BYTES     limit total member payload size\n"
		"  -o, --output=FILE        write the archive to FILE\n"
		"  -t, --timeout=MS         limit each collector and file read\n"
		"      --help                 display this help and exit\n"
		"      --version              output version information and exit\n",
		"Only root may create an archive.  The archive and its temporary files are\n"
		"created with mode 0600.  The default payload limit is 64 MiB and the default\n"
		"timeout is 10 seconds.  An existing FILE is never overwritten."
	},{
		"cat","[OPTION]... [FILE]...","Copy files to standard output.",
		"  -A, --show-all          equivalent to -vET\n"
		"  -b, --number-nonblank   number nonempty lines, overriding -n\n"
		"  -e                      equivalent to -vE\n"
		"  -E, --show-ends         display $ at line ends and ^M before CRLF\n"
		"  -n, --number            number all output lines\n"
		"  -s, --squeeze-blank     suppress repeated empty output lines\n"
		"  -t                      equivalent to -vT\n"
		"  -T, --show-tabs         display TAB characters as ^I\n"
		"  -u                      ignored\n"
		"  -v, --show-nonprinting  use ^ and M- notation for nonprinting bytes\n",
		"With no FILE, or when FILE is -, read standard input."
	},{
		"clear","[-x]","Clear the terminal screen.",
		"  -x                       do not clear the scrollback buffer\n",
		"Writes ANSI cursor-home and erase-display sequences."
	},{
		"cmp","[OPTION]... FILE1 [FILE2 [SKIP1 [SKIP2]]]",
		"Compare two files byte by byte.",
		"  -b, --print-bytes        print differing byte representations\n"
		"  -i, --ignore-initial=SKIP[:SKIP2]\n"
		"                           skip initial bytes in both inputs\n"
		"  -l, --verbose            list every differing byte in octal\n"
		"  -n, --bytes=LIMIT        compare at most LIMIT bytes\n"
		"  -s, --quiet, --silent    suppress normal comparison output\n",
		"FILE2 defaults to standard input; - also denotes standard input.  SKIP1,\n"
		"SKIP2, SKIP, and LIMIT accept base-0 numbers and k/K, M, G, T, P, E, Z,\n"
		"or Y suffixes; B selects decimal and iB binary scaling. Status is 0 for\n"
		"equal input, 1 for different input, and 2 for an error."
	},{
		"comm","[OPTION]... FILE1 FILE2","Compare two sorted files in three columns.",
		"  -1, --suppress-column-1 suppress lines unique to FILE1\n"
		"  -2, --suppress-column-2 suppress lines unique to FILE2\n"
		"  -3, --suppress-column-3 suppress lines common to both files\n"
		"      --check-order       check that input is correctly sorted\n"
		"      --nocheck-order     do not check input ordering\n"
		"      --output-delimiter=STR\n"
		"                           separate columns with STR\n"
		"      --total             print a summary line\n"
		"  -z, --zero-terminated   use NUL-delimited records\n",
		"Inputs are checked for bytewise sort order by default. An empty output\n"
		"delimiter uses NUL. One FILE, but not both, may be - for standard input."
	},{
		"cp","[OPTION]... SOURCE DEST\n"
		"       cp [OPTION]... SOURCE... DIRECTORY\n"
		"       cp [OPTION]... -t DIRECTORY SOURCE...","Copy files and directory trees.",
		"  -a, --archive            copy recursively, preserving symbolic links\n"
		"  -b                       make a backup of each existing destination\n"
		"      --backup[=CONTROL]   select simple, numbered, or existing backups\n"
		"      --copy-contents      copy special-file contents when recursive\n"
		"      --debug              explain the selected copy method\n"
		"  -d, -P, --no-dereference preserve symbolic links instead of following them\n"
		"  -f, --force              remove and retry a destination that cannot open\n"
		"  -H                       follow command-line symbolic links\n"
		"  -L, --dereference        follow every symbolic link\n"
		"  -i, --interactive        ask before replacing an existing destination\n"
		"      --keep-directory-symlink follow an existing destination directory symlink\n"
		"  -n, --no-clobber         do not replace existing destinations\n"
		"      --parents            preserve SOURCE path components under DIRECTORY\n"
		"  -R, -r, --recursive      copy directories recursively\n"
		"      --remove-destination unlink each destination before opening it\n"
		"      --sparse=WHEN        control creation of holes: always or never\n"
		"      --strip-trailing-slashes remove trailing slashes from SOURCE operands\n"
		"  -S, --suffix=SUFFIX      override the usual backup suffix\n"
		"  -s, --symbolic-link      create symbolic links instead of copying\n"
		"  -t, --target-directory=DIR copy every SOURCE into DIR\n"
		"  -T, --no-target-directory treat DEST as an ordinary path\n"
		"      --update=MODE        use all, none, or none-fail replacement policy\n"
		"  -v, --verbose            report each copy performed\n"
		"      --version            output version information and exit\n",
		"MODE is all, none, or none-fail. CONTROL is none, numbered, existing,\n"
		"or simple. Multiple SOURCE operands require DEST to be a directory unless\n"
		"--target-directory is used."
	},{
		"crc32","[FILE]...","Calculate CRC-32 checksums.",NULL,
		"With no FILE, read standard input and print only the checksum.  With file\n"
		"operands, print an eight-digit hexadecimal checksum followed by each name.\n"
		"A FILE of - reads standard input. Use -- before a dash-leading file name."
	},{
		"cut","OPTION... [FILE]...",
		"Select bytes, characters, or fields from lines.",
		"  -b, --bytes=LIST         select only these bytes\n"
		"  -c, --characters=LIST    select these characters (byte-oriented)\n"
		"      --complement         select the complement of LIST\n"
		"  -d, --delimiter=CHAR     use CHAR instead of TAB as field delimiter\n"
		"  -f, --fields=LIST        select only these fields\n"
		"  -n                        ignored\n"
		"      --output-delimiter=STRING\n"
		"                           separate selected fields with STRING\n"
		"  -s, --only-delimited     omit lines without a field delimiter\n"
		"  -z, --zero-terminated    use NUL-delimited records\n",
		"Use exactly one of -b, -c, and -f.  LIST is a comma-separated sequence of\n"
		"N, N-, N-M, or -M ranges; positions start at 1.  CHAR must be one byte.\n"
		"With no FILE, or when FILE is -, read standard input."
	},{
		"date","[OPTION]... [+FORMAT]",
		"Display dates and times.",
		"  -d, --date=DATE          display DATE instead of the current time\n"
		"  -f, --file=DATEFILE      display each date found in DATEFILE\n"
		"  -D FORMAT                parse DATE using FORMAT\n"
		"  -I[PRECISION], --iso-8601[=PRECISION]\n"
		"                           use ISO 8601 date or date-time format\n"
		"  -R, --rfc-email          use RFC 5322 date and time format\n"
		"  -r, --reference=FILE     display the modification time of FILE\n"
		"      --rfc-3339=PRECISION use date, seconds, or ns RFC 3339 output\n"
		"  -s, --set=DATE           set the time described by DATE\n"
		"  -u, --utc, --universal   display Coordinated Universal Time\n"
		"      --version            output version information and exit\n",
		"PRECISION is date, hours, minutes, seconds, or ns.  DATE accepts @EPOCH,\n"
		"YYYY-MM-DD[ HH:MM[:SS]], YYYY-MM-DDTHH:MM[:SS],\n"
		"YYYY.MM.DD-HH:MM[:SS], or HH:MM[:SS].  With -D, supported input fields are\n"
		"%%, %Y, %y, %m, %d, %H, %M, and %S.\n"
		"\n"
		"Output conversions: %% a A b B c C d D e F g G h H I j k l m M n N p P\n"
		"q r R s S t T u U V w W x X y Y z :z ::z :::z Z.  A conversion follows %,\n"
		"and may use -, _, 0, +, ^, or # flags, a decimal width, and E or O modifiers."
	},{
		"dirname","[OPTION]... NAME...","Strip the last component from each NAME.",
		"  -z, --zero               terminate output records with NUL\n",
		"Trailing slashes are removed.  If NAME has no directory component, print .\n"
		"Use -- before a NAME that begins with -."
	},{
		"echo","[-neE] [STRING]...","Write arguments to standard output.",
		"  -n                       do not output the trailing newline\n"
		"  -e                       enable interpretation of backslash escapes\n"
		"  -E                       disable interpretation of backslash escapes\n",
		"With -e, recognize \\\\, \\a, \\b, \\c, \\e, \\E, \\f, \\n, \\r, \\t, \\v,\n"
		"\\0NNN (up to three octal digits), and \\xHH (up to two hex digits)."
	},{
		"env","[OPTION]... [-] [NAME=VALUE]... [COMMAND [ARG]...]",
		"Run a command in a modified environment.",
		"  -0, --null               end printed environment records with NUL\n"
		"  -a, --argv0=ARG          pass ARG as COMMAND's zeroth argument\n"
		"  -C, --chdir=DIR          change to DIR before running COMMAND\n"
		"  -, -i, --ignore-environment\n"
		"                           start with an empty environment\n"
		"  -u, --unset=NAME         remove NAME from the environment\n",
		"With no COMMAND, print the resulting environment; --null changes its record\n"
		"terminator. Options end at the first NAME=VALUE or COMMAND; COMMAND arguments\n"
		"are passed unchanged. --argv0 and --chdir require COMMAND. Status is 125 if\n"
		"env fails, 126 if COMMAND is found but cannot run, 127 if it is not found,\n"
		"or the status returned by COMMAND."
	},{
		"false","","Return an unsuccessful status.",NULL,
		"Normal status is 1."
	},{
		"fold","[OPTION]... [FILE]...","Wrap input lines to a selected width.",
		"  -b, --bytes              count bytes instead of display columns\n"
		"  -c, --characters         count characters instead of display columns\n"
		"  -s, --spaces             break at a blank when possible\n"
		"  -w, --width=WIDTH        use WIDTH columns instead of 80\n",
		"WIDTH must be positive.  The obsolete -WIDTH form is also accepted.  With\n"
		"no FILE, or when FILE is -, read standard input."
	},{
		"getty","[-i] [-n] [-w] [-f ISSUE] [-l LOGIN] BAUD TTY [TERM]",
		"Open and initialize a terminal line.",
		"  -f, --issue-file=ISSUE   use ISSUE instead of /etc/issue\n"
		"  -h, --flow-control       enable RTS/CTS hardware flow control\n"
		"  -i, --noissue            do not display an issue file\n"
		"  -l, --login-program=LOGIN\n"
		"                           use LOGIN instead of /bin/login\n"
		"  -L, --local-line         force a local line without modem control\n"
		"  -n, --no-prompt          do not prompt for a login name\n"
		"  -w, --wait-cr            wait for input before displaying the issue\n",
		"BAUD is a comma-separated decimal list.\n"
		"A bare TTY name is opened below /dev, a path is used verbatim, and - uses\n"
		"the current terminal. TERM defaults to linux. Options may appear anywhere."
	},{0},
};
