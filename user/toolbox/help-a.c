/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_a[]={
	{
		"arch","","Print the machine architecture.",NULL,
		"Additional operands are ignored."
	},{
		"base64","[-d] [-w COLS] [FILE]",
		"Encode or decode Base64 data.",
		"  -d, --decode             decode data\n"
		"  -w, --wrap=COLS          wrap encoded lines after COLS characters\n",
		"The default wrap width is 76; use 0 to disable wrapping.  With no FILE,\n"
		"or when FILE is -, read standard input.  Decoding ignores bytes outside\n"
		"the Base64 alphabet except where they make padding invalid."
	},{
		"basename","NAME [SUFFIX]","Strip directory and suffix from NAME.",NULL,
		"Trailing slashes and the leading directory are removed.  A matching\n"
		"SUFFIX is then removed.  Use -- before a NAME that begins with -."
	},{
		"cat","[-u] [FILE]...","Copy files to standard output.",
		"  -u                       accepted for compatibility; has no effect\n",
		"With no FILE, or when FILE is -, read standard input."
	},{
		"clear","","Clear the terminal screen.",NULL,
		"Writes the ANSI cursor-home and erase-display sequences."
	},{
		"cmp","[-l] [-s] [-n LIMIT] FILE1 [FILE2 [SKIP1 [SKIP2]]]",
		"Compare two files byte by byte.",
		"  -l, --verbose            list every differing byte in octal\n"
		"  -n, --bytes=LIMIT        compare at most LIMIT bytes\n"
		"  -s, --quiet, --silent    suppress normal comparison output\n",
		"FILE2 defaults to standard input; - also denotes standard input.  SKIP1,\n"
		"SKIP2, and LIMIT are decimal byte counts without suffixes.  Status is 0\n"
		"for equal input, 1 for different input, and 2 for an error."
	},{
		"comm","[-123] FILE1 FILE2","Compare two sorted files in three columns.",
		"  -1, --suppress-column-1 suppress lines unique to FILE1\n"
		"  -2, --suppress-column-2 suppress lines unique to FILE2\n"
		"  -3, --suppress-column-3 suppress lines common to both files\n",
		"Inputs must be sorted in bytewise order.  A FILE of - reads standard input."
	},{
		"cp","[-afRr] SOURCE... DEST","Copy files and directory trees.",
		"  -a, --archive            copy recursively, preserving symbolic links\n"
		"  -f, --force              remove and retry a destination that cannot open\n"
		"  -R, -r, --recursive      copy directories recursively\n",
		"Multiple SOURCE operands require DEST to be a directory.  Archive mode is\n"
		"limited to recursive copying and does not preserve all file metadata."
	},{
		"crc32","[FILE]...","Calculate CRC-32 checksums.",NULL,
		"With no FILE, read standard input and print only the checksum.  With file\n"
		"operands, print an eight-digit hexadecimal checksum followed by each name.\n"
		"A FILE of - reads standard input."
	},{
		"cut","(-b LIST | -c LIST | -f LIST) [-n] [-d CHAR] [-s] [FILE]...",
		"Select bytes, characters, or fields from lines.",
		"  -b, --bytes=LIST         select only these bytes\n"
		"  -c, --characters=LIST    select these characters (byte-oriented)\n"
		"  -d, --delimiter=CHAR     use CHAR instead of TAB as field delimiter\n"
		"  -f, --fields=LIST        select only these fields\n"
		"  -n                       accepted for compatibility; has no effect\n"
		"  -s, --only-delimited     omit lines without a field delimiter\n",
		"Use exactly one of -b, -c, and -f.  LIST is a comma-separated sequence of\n"
		"N, N-, N-M, or -M ranges; positions start at 1.  CHAR must be one byte.\n"
		"With no FILE, or when FILE is -, read standard input."
	},{
		"date","[-uR] [-I[PRECISION]] [-d DATE] [-D FORMAT] [-r FILE] "
		"[-s DATE] [+FORMAT]",
		"Display dates and times.",
		"  -d, --date=DATE          display DATE instead of the current time\n"
		"  -D FORMAT                parse DATE using FORMAT\n"
		"  -I[PRECISION], --iso-8601[=PRECISION]\n"
		"                           use ISO 8601 date or date-time format\n"
		"  -R, --rfc-email          use RFC 5322 date and time format\n"
		"  -r, --reference=FILE     display the modification time of FILE\n"
		"  -s DATE                  recognized, but setting the clock is unsupported\n"
		"  -u, --utc, --universal   display Coordinated Universal Time\n",
		"PRECISION is date, hours, minutes, seconds, or ns.  DATE accepts @EPOCH,\n"
		"YYYY-MM-DD[ HH:MM[:SS]], YYYY-MM-DDTHH:MM[:SS],\n"
		"YYYY.MM.DD-HH:MM[:SS], or HH:MM[:SS].  With -D, supported input fields are\n"
		"%%, %Y, %y, %m, %d, %H, %M, and %S.  A positional date is recognized, but\n"
		"setting the system clock is not supported.\n"
		"\n"
		"Output conversions: %% a A b B c C d D e F g G h H I j k l m M n N p P\n"
		"q r R s S t T u U V w W x X y Y z :z ::z :::z Z.  A conversion follows %,\n"
		"and may use -, _, or 0 padding, a decimal width, and E or O modifiers."
	},{
		"dirname","NAME","Strip the last component from NAME.",NULL,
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
		"env","[-i] [-u NAME] [NAME=VALUE]... [COMMAND [ARG]...]",
		"Run a command in a modified environment.",
		"  -, -i, --ignore-environment\n"
		"                           start with an empty environment\n"
		"  -u, --unset=NAME         remove NAME from the environment\n",
		"With no COMMAND, print the resulting environment.  Status is 125 if env\n"
		"fails, 126 if COMMAND is found but cannot run, 127 if it is not found, or\n"
		"the status returned by COMMAND."
	},{
		"false","[ARGUMENT]...","Return an unsuccessful status.",NULL,
		"Arguments other than --help are ignored; normal status is 1."
	},{
		"fold","[-bs] [-w WIDTH] [FILE]...","Wrap input lines to a selected width.",
		"  -b, --bytes              count bytes instead of display columns\n"
		"  -s, --spaces             break at a blank when possible\n"
		"  -w, --width=WIDTH        use WIDTH columns instead of 80\n",
		"WIDTH must be positive.  The obsolete -WIDTH form is also accepted.  With\n"
		"no FILE, or when FILE is -, read standard input."
	},{
		"getty","[-L] [-h] [-i] [-n] [-w] [-f ISSUE] [-l LOGIN] BAUD TTY [TERM]",
		"Open and initialize a terminal line.",
		"  -f, --issue-file=ISSUE   use ISSUE instead of /etc/issue\n"
		"  -h, --flow-control       accepted for compatibility; has no effect\n"
		"  -i, --noissue            do not display an issue file\n"
		"  -l, --login-program=LOGIN\n"
		"                           use LOGIN instead of /bin/login\n"
		"  -L, --local-line         accepted for compatibility; has no effect\n"
		"  -n, --no-prompt          do not prompt for a login name\n"
		"  -w, --wait-cr            wait for input before displaying the issue\n",
		"BAUD is a comma-separated decimal list; it is validated but not applied.\n"
		"A bare TTY name is opened below /dev, a path is used verbatim, and - uses\n"
		"the current terminal.  TERM defaults to linux.  Short options cannot be\n"
		"combined in one argument."
	},{0},
};
