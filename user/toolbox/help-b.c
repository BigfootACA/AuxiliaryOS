/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_b[]={
	{
		"grep","[OPTION]... PATTERN [FILE]...\n"
		"       grep [OPTION]... -e PATTERN [-e PATTERN]... [FILE]...",
		"Print lines that match one or more patterns.",
		"  -E, --extended-regexp       use extended regular expressions\n"
		"  -F, --fixed-strings         match literal strings\n"
		"  -G, --basic-regexp          use basic regular expressions; this is default\n"
		"  -e, --regexp=PATTERN        add a pattern; may be repeated\n"
		"  -i, --ignore-case           ignore case distinctions\n"
		"      --no-ignore-case        do not ignore case distinctions\n"
		"  -v, --invert-match          select nonmatching lines\n"
		"  -n, --line-number           prefix output with line numbers\n"
		"  -c, --count                 print only selected-line counts\n"
		"  -H, --with-filename         always print file name prefixes\n"
		"  -h, --no-filename           never print file name prefixes\n"
		"  -q, --quiet, --silent       stop after the first selected line\n"
		"  -s, --no-messages           suppress input error messages\n",
		"With no FILE, or FILE -, read standard input. Up to 64 -e patterns are\n"
		"accepted. Patterns use POSIX basic regular expressions by default; -E\n"
		"selects POSIX extended syntax. Options may appear before or after operands.\n"
		"Status is 0 for a match, 1 for none, 2 on error."
	},{
		"head","[OPTION]... [FILE]...",
		"Print the first part of each file.",
		"  -c, --bytes=N               print the first N bytes\n"
		"  -n, --lines=N               print the first N lines\n"
		"  -NUM                        equivalent to -n NUM\n"
		"  -q, --quiet, --silent       never print file headers\n"
		"  -v, --verbose               always print file headers\n"
		"  -z, --zero-terminated       use NUL as the line delimiter\n",
		"A leading + starts at item N; a leading - prints all but the last N items.\n"
		"The default is 10 lines. Counts accept b, kB, K, MB, M, and larger decimal\n"
		"or binary suffixes. With no FILE, or FILE -, read standard input."
	},{
		"kill","[OPTION]... PID...\n"
		"       kill -l [SIGNAL]\n"
		"       kill -L\n"
		"       kill -p PID...",
		"Send a signal to one or more processes.",
		"  -SIGNAL                     same as -s SIGNAL\n"
		"  -s, --signal=SIGNAL         send SIGNAL instead of TERM\n"
		"  -l, --list[=SIGNAL]         list or convert signal names and numbers\n"
		"  -L, --table                 list signal names and numbers\n"
		"  -p, --pid                   print process IDs without signaling\n"
		"  -h                          display this help and exit\n"
		"      --verbose               report each successful signal\n",
		"SIGNAL may be a name, number, RTMIN+N, or RTMAX-N, with an optional SIG "
		"prefix. With -l, a hexadecimal value is treated as a signal mask. Options "
		"may appear before or after PID operands."
	},{
		"killall","[OPTION]... NAME...",
		"Send a signal to processes selected by task name.",
		"  -I, --ignore-case           ignore case when matching names\n"
		"  -g, --process-group         signal each matching process group once\n"
		"  -i, --interactive           ask before signaling each match\n"
		"  -s, --signal=SIGNAL         send SIGNAL instead of TERM\n"
		"  -SIGNAL                     select a signal by name or number\n"
		"  -l, --list                  list known signal names\n"
		"  -q, --quiet                 suppress no-process diagnostics\n"
		"  -r, --regexp                treat NAME as an extended regular expression\n"
		"  -v, --verbose               report each successful signal\n"
		"  -w, --wait                  wait for signaled tasks to terminate\n",
		"NAME matches a complete task name unless --regexp is used. Options may "
		"appear before or after NAME; -- treats every remaining argument as a name.\n"
		"Quiet mode does not change a no-match failure."
	},{
		"ln","-s [OPTION]... TARGET LINK_NAME\n"
		"       ln -s [OPTION]... TARGET\n"
		"       ln -s [OPTION]... TARGET... DIRECTORY",
		"Create symbolic links.",
		"  -s, --symbolic              create symbolic links\n"
		"  -f, --force                 remove an existing destination\n"
		"  -n, --no-dereference        treat a destination symlink as a link name\n",
		"With one TARGET, create a link to it in the current directory using its "
		"base name."
	},{
		"login","[-p] [--] [USER]",
		"Start a login session.",
		"  -p, --preserve-environment  preserve variables not reset by login\n",
		"If USER is omitted, prompt for it. Only /etc/passwd entries with an empty\n"
		"password field are accepted."
	},{
		"ls","[OPTION]... [FILE]...",
		"List information about FILEs (the current directory by default).",
		"  -a, --all                   do not ignore entries starting with .\n"
		"  -A, --almost-all            do not list implied . and ..\n"
		"  -d, --directory             list directories themselves, not their contents\n"
		"  -F, --classify[=WHEN]       append an indicator (one of */=>@|) WHEN\n"
		"  -l                          use a long listing format\n"
		"  -C                          list entries by columns\n"
		"  -x                          list entries by lines instead of by columns\n"
		"  -1                          list one file per line\n"
		"  -w WIDTH                    set column output width; 0 means no limit\n"
		"      --width=WIDTH           same as -w WIDTH\n"
		"      --format=FORMAT         select the output format\n",
		"Directory entries are sorted by name. WHEN is always (the default), auto, or\n"
		"never. Indicators are / for directories, @ for symbolic links, | for FIFOs,\n"
		"= for sockets, and * for executable files.\n\n"
		"FORMAT may be single-column (-1), vertical (-C), horizontal or across (-x),\n"
		"and long or verbose (-l); the default is vertical. Output width defaults to\n"
		"COLUMNS, then the terminal width, then 80 columns. Options may appear before\n"
		"or after FILE operands. -- ends option processing for dash-leading names.\n\n"
		"Exit status is 0 on success and 1 if an error occurs."
	},{
		"mkdir","[OPTION]... DIRECTORY...",
		"Create directories.",
		"  -p, --parents               create parents and ignore existing directories\n"
		"  -m, --mode=MODE             set the permission mode\n"
		"  -v, --verbose               report each created directory\n",
		"MODE accepts octal permissions or chmod-style u/g/o/a symbolic clauses.\n"
		"The default mode is 0777; parent directories created by -p use 0777."
	},{
		"mktemp","[OPTION]... [TEMPLATE]",
		"Create a temporary file or directory.",
		"  -d, --directory             create a directory instead of a file\n"
		"  -q, --quiet                 suppress failure diagnostics\n"
		"  -u, --dry-run               print an unused name without creating it\n"
		"  -p DIR                      interpret TEMPLATE relative to DIR\n"
		"  -t                          interpret TEMPLATE relative to TMPDIR\n"
		"      --suffix=SUFFIX         append SUFFIX to TEMPLATE\n"
		"      --tmpdir[=DIR]          use DIR, or TMPDIR when DIR is omitted\n",
		"TEMPLATE must contain at least three consecutive X characters in its final\n"
		"component and defaults to tmp.XXXXXXXXXX. SUFFIX may not contain a slash.\n"
		"TMPDIR defaults to /tmp. Files use mode 0600; directories use mode 0700."
	},{
		"mknod","[OPTION]... NAME TYPE MAJOR MINOR",
		"Create a block or character device node.",
		"  -m, --mode=MODE             set the permission mode\n",
		"MODE accepts octal permissions or chmod-style u/g/o/a symbolic clauses.\n"
		"TYPE is b for block or c/u for character. A MAJOR or MINOR beginning with\n"
		"0x or 0X is hexadecimal, one beginning with 0 is octal, and all others are\n"
		"decimal. The default mode is 0666. Options may appear before or after operands."
	},{
		"mv","[OPTION]... SOURCE DEST\n"
		"       mv [OPTION]... SOURCE... DIRECTORY",
		"Move or rename files.",
		"  -f, --force                 remove the destination when necessary\n",
		"Cross-filesystem moves replace non-directory destinations and empty\n"
		"directories, but do not merge into nonempty directories. The source is\n"
		"removed only after the complete copy succeeds."
	},{
		"nl","[OPTION]... [FILE]...",
		"Number input lines.",
		"  -b, --body-numbering=STYLE  use a (all), t (nonempty), or n (none)\n"
		"  -i, --line-increment=N      increment line numbers by N\n"
		"  -s, --number-separator=STR  separate the number and input with STR\n"
		"  -v, --starting-line-number=N set the first line number\n"
		"  -w, --number-width=N        set the number field width\n",
		"Defaults are style t, first number 1, increment 1, width 6, and a tab\n"
		"separator. Numbers are nonnegative and at most INT_MAX; width is 1..1000."
	},{
		"nohup","[--] COMMAND [ARGUMENT]...",
		"Run a command with hangups ignored.",NULL,
		"Terminal input uses an unreadable /dev/null descriptor. Terminal output is\n"
		"appended to nohup.out or\n"
		"$HOME/nohup.out, and terminal standard error follows standard output.\n"
		"Status is 125 for a nohup failure, 126 for an unexecutable command, and 127\n"
		"when COMMAND is not found; otherwise COMMAND's status is returned."
	},{
		"paste","[OPTION]... [FILE]...",
		"Merge corresponding or serial input lines.",
		"  -s, --serial                paste one file at a time\n"
		"  -d, --delimiters=LIST       cycle through delimiters in LIST\n"
		"  -z, --zero-terminated       use NUL-delimited records\n",
		"The default delimiter is tab. LIST recognizes \\n, \\t, \\\\, and \\0; \\0 emits\n"
		"nothing, as does an empty LIST. With no FILE, or FILE -, read standard input."
	},{
		"pidof","[OPTION]... NAME...",
		"Find process IDs by exact task name.",
		"  -s, --single-shot           print only one matching process ID\n"
		"  -q, --quiet                 print nothing; report matches by status\n"
		"  -o, --omit-pid=PID[,PID...] omit PIDs; may repeat; PID may be %PPID\n"
		"  -S, --separator=STRING      separate process IDs with STRING\n",
		"Matching process IDs are printed from highest to lowest; pidof omits itself.\n"
		"Options may appear before or after NAME; -- treats every remaining argument "
		"as a name."
	},{
		"printf","FORMAT [ARGUMENT]...\n"
		"       printf -- FORMAT [ARGUMENT]...",
		"Format and print arguments.",NULL,
		"Conversions are %b, %c, %d, %i, %o, %q, %u, %x, %X, %s, and %%. Flags #,\n"
		"0, -, space, and + plus decimal or argument-supplied width and precision are\n"
		"supported for the corresponding C conversions.\n"
		"Escapes include \\\" (double quote), \\\\ (backslash), \\a, \\b, \\c, \\e, \\E,\n"
		"\\f, \\n, \\r, \\t, and \\v.\n"
		"FORMAT accepts \\OOO, \\xHH, \\uHHHH, and \\UHHHHHHHH; %b accepts \\0OOO\n"
		"and the hexadecimal and Unicode escapes. \\c stops\n"
		"all output. FORMAT repeats while arguments remain."
	},{
		"printenv","[NAME]...",
		"Print environment variables.",
		"  -0, --null                  terminate output records with NUL\n",
		"With no NAME, print all NAME=VALUE entries. Otherwise print each requested\n"
		"value and return failure if any variable is unset."
	},{
		"ps","[OPTION]...",
		"Report process status.",
		"  -A, -e                      select all processes\n"
		"  -C, --command=NAME[,NAME...] select command names\n"
		"  -g, --group=PGID[,PGID...] select process groups\n"
		"  -p, --pid=PID[,PID...]      select process IDs\n"
		"  -s, --sid=SID[,SID...]      select session IDs\n"
		"      --ppid=PID[,PID...]     select parent process IDs\n"
		"  -f, --full                  show PID, PPID, state, and command\n"
		"  -j                          show PID, PGID, SID, state, and command\n"
		"  -o, --format=FIELDS         select output fields\n"
		"      --sort=[+|-]FIELD       sort by FIELD\n"
		"      --no-headers            omit the header line\n",
		"FIELDS is a comma- or space-separated list of pid, ppid, pgid, sid, stat,\n"
		"and comm. Selection lists are combined; default output is PID, STAT, COMMAND."
	},{0},
};
