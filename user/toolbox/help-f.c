/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_f[]={
	{
		"bits","[OPTION]... [MASK_OR_LIST]...","Convert bit masks and bit lists.",
		"  -b, --binary             print a binary mask\n"
		"  -g, --grouped-mask       print comma-separated 32-bit hex groups\n"
		"  -l, --list               print a compressed bit list\n"
		"  -m, --mask               print a hexadecimal mask\n"
		"  -w, --width=N            set the maximum width, up to 8192 bits\n",
		"Inputs use hexadecimal masks such as 0xeec2 or lists such as 1,6-9. With no\n"
		"arguments, convert one input line at a time."
	},{
		"cal","[OPTION]... [[[DAY] MONTH] YEAR]","Display a calendar.",
		"  -1, --one                show one month\n"
		"  -3, --three              show the previous, current, and next month\n"
		"  -j, --julian             show day-of-year numbers\n"
		"  -m, --monday             start weeks on Monday\n"
		"  -n, --months=N           show N months\n"
		"  -s, --sunday             start weeks on Sunday\n"
		"  -Y, --twelve             show twelve months from the selected month\n"
		"  -y, --year               show the whole year\n",
		"MONTH may be a number or a month name. With no argument, show the current month."
	},{
		"colrm","[START [STOP]]","Remove selected display columns from standard input.",NULL,
		"Columns are numbered from 1. With only START, remove through the end of each line."
	},{
		"column","[OPTION]... [FILE]...","Arrange input in columns.",
		"  -c, --output-width=N     set output width in columns\n"
		"  -L, --keep-empty-lines   preserve empty input lines in table mode\n"
		"  -o, --output-separator=S separate table columns with S\n"
		"  -s, --separator=CHARS    split table fields on CHARS\n"
		"  -t, --table              determine columns from input fields\n"
		"  -x, --fillrows           fill rows before columns\n",
		"With no FILE, or when FILE is -, read standard input."
	},{
		"free","[OPTION]...","Display physical memory usage.",
		"  -b, --bytes              display bytes\n"
		"  -c, --count=N            display N samples\n"
		"  -g, --gibi               display GiB\n"
		"  -h, --human              print human-readable units\n"
		"  -k, --kibi               display KiB\n"
		"  -L, --line               print each sample on one line\n"
		"  -m, --mebi               display MiB\n"
		"  -s, --seconds=N          repeat every N seconds\n"
		"      --si                 use powers of 1000 with --human\n"
		"  -t, --total              add a total row\n"
		"  -w, --wide               separate buffers and cache columns\n",
		"Memory values are read from /proc/meminfo."
	},{
		"getopt","OPTSTRING PARAMETERS\n"
		"       getopt [OPTION]... --options OPTSTRING [--] PARAMETERS",
		"Parse command options and emit a canonical argument list.",
		"  -a, --alternative        permit long options with one leading dash\n"
		"  -l, --longoptions=LIST   recognize comma-separated long options\n"
		"  -n, --name=NAME          use NAME in parser diagnostics\n"
		"  -o, --options=OPTSTRING  specify short options\n"
		"  -q, --quiet              suppress parser diagnostics\n"
		"  -Q, --quiet-output       perform parsing without normal output\n"
		"  -s, --shell=sh|bash      select shell quoting conventions\n"
		"  -T, --test               test for enhanced getopt; return status 4\n"
		"  -u, --unquoted           do not quote output arguments\n",
		"Append : to a long option for a required argument and :: for an optional one."
	},{
		"look","[OPTION]... STRING [FILE]","Print lines beginning with STRING.",
		"  -d, --alphanum           compare only blanks and alphanumeric characters\n"
		"  -f, --ignore-case        ignore case distinctions\n"
		"  -t, --terminate=CHAR     end STRING at CHAR\n",
		"FILE defaults to /usr/share/dict/words; - denotes standard input."
	},{
		"namei","[OPTION]... PATH...","Follow each component of a pathname.",
		"  -l, --long               show modes and owners\n"
		"  -m, --modes              show file type and permission bits\n"
		"  -n, --nosymlinks         stop after encountering a symbolic link\n"
		"  -o, --owners             show owner and group names\n"
		"  -v, --vertical           vertically align metadata\n",
		"Each component is inspected with lstat and symbolic-link targets are displayed."
	},{
		"nologin","[OPTION]","Politely refuse a login.",
		"  -c, --command=COMMAND    accept COMMAND from a su invocation\n",
		"Print /etc/nologin.txt when present and return failure."
	},{
		"pgrep","[OPTION]... PATTERN","Print process IDs selected by name or command line.",
		"  -a, --list-full          print PID and full command line\n"
		"  -c, --count              print the number of matches\n"
		"  -d, --delimiter=STRING   set the output delimiter\n"
		"  -f, --full               match the full command line\n"
		"  -g, --pgroup=LIST        match process groups\n"
		"  -i, --ignore-case        ignore case distinctions\n"
		"  -l, --list-name          print PID and process name\n"
		"  -n, --newest            select the newest matching PID\n"
		"  -o, --oldest            select the oldest matching PID\n"
		"  -p, --pid=LIST           match only listed PIDs\n"
		"  -P, --parent=LIST        match parent PIDs\n"
		"  -q, --quiet              suppress normal output\n"
		"  -s, --session=LIST       match session IDs\n"
		"  -v, --inverse            invert the selection\n"
		"  -x, --exact              require a whole-name match\n",
		"LIST is comma-separated. PATTERN is a POSIX extended regular expression."
	},{
		"pkill","[OPTION]... PATTERN","Send a signal to processes selected by name.",
		"  -SIGNAL                  select the signal by name or number\n"
		"  -c, --count              print the number of matches\n"
		"  -e, --echo               report signaled processes\n"
		"  -f, --full               match the full command line\n"
		"  -g, --pgroup=LIST        match process groups\n"
		"  -i, --ignore-case        ignore case distinctions\n"
		"  -n, --newest            select the newest matching PID\n"
		"  -o, --oldest            select the oldest matching PID\n"
		"  -p, --pid=LIST           match only listed PIDs\n"
		"  -P, --parent=LIST        match parent PIDs\n"
		"  -q, --quiet              suppress normal output\n"
		"  -s, --session=LIST       match session IDs\n"
		"      --signal=SIGNAL      send SIGNAL instead of TERM\n"
		"  -v, --inverse            invert the selection\n"
		"  -x, --exact              require a whole-name match\n",
		"LIST is comma-separated. PATTERN is a POSIX extended regular expression."
	},{
		"prtstat","[OPTION]... PID...","Print process status information.",
		"  -r, --raw                print the raw /proc/PID/status contents\n",
		"The formatted view includes the process name, state, and parent PID."
	},{
		"rename","[OPTION]... SUBSTRING REPLACEMENT FILE...","Rename files by string substitution.",
		"  -a, --all                replace every occurrence\n"
		"  -l, --last               replace only the last occurrence\n"
		"  -n, --no-act             show changes without renaming\n"
		"  -o, --no-overwrite       do not replace existing files\n"
		"  -v, --verbose            report each renamed file\n",
		"Without --all or --last, replace the first matching occurrence."
	},{
		"uuidgen","[OPTION]...","Generate UUID values.",
		"  -6, --time-v6            generate a version 6 UUID\n"
		"  -7, --time-v7            generate a version 7 UUID\n"
		"  -C, --count=N            generate N UUIDs\n"
		"  -r, --random             generate a random version 4 UUID\n"
		"  -t, --time               generate a time version 1 UUID\n",
		"Random bytes are obtained from /dev/urandom when available."
	},{
		"uuidparse","[OPTION]... UUID...","Parse UUID values.",
		"  -n, --noheadings         omit column headings\n"
		"  -r, --raw                use unaligned output\n",
		"Output identifies the UUID variant and version type."
	},{
		"waitpid","[OPTION]... PID...","Wait until selected processes exit.",
		"  -c, --count=N            return after N process exits\n"
		"  -e, --exited             accept processes already gone\n"
		"  -t, --timeout=SECONDS    set a maximum wait time\n"
		"  -v, --verbose            report each observed exit\n",
		"Processes are observed through signal-zero existence checks."
	},{
		"whereis","[OPTION]... NAME...","Locate executable commands.",
		"  -b, --binaries           search executable paths\n"
		"  -l, --list               print the effective search paths\n",
		"Each output line starts with NAME: followed by matching executable paths."
	},{0},
};
