/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_c[]={
	{
		"pstree","[-p|--show-pids] [PID|root]",
		"Display processes as a tree.",
		"  -p, --show-pids           show PIDs after process names\n",
		"PID defaults to 1. The literal operand root displays every process tree; "
		"other user names are not supported."
	},{
		"pwd","[-L|--logical] [-P|--physical]",
		"Print the current working directory.",
		"  -L, --logical             accept the logical-path compatibility option\n"
		"  -P, --physical            accept the physical-path compatibility option\n",
		"Both options currently print the same getcwd() result."
	},{
		"readlink","[-n|--no-newline] FILE",
		"Print the stored target of a symbolic link.",
		"  -n, --no-newline          do not output the trailing newline\n",
		"Exactly one FILE is required. Canonicalization modes are not supported."
	},{
		"rev","[FILE]...","Reverse the characters in each input line.",NULL,
		"With no FILE, or when FILE is -, read standard input."
	},{
		"rm","[-fRr] FILE...","Remove files or directory trees.",
		"  -f, --force               ignore nonexistent files and missing operands\n"
		"  -r, -R, --recursive       remove directories and their contents\n",
		NULL
	},{
		"rmdir","[-p|--parents] DIRECTORY...","Remove empty directories.",
		"  -p, --parents             remove DIRECTORY and its empty parent components\n",
		NULL
	},{
		"seq","[-w|--equal-width] [-s|--separator STRING] "
		"[FIRST [INCREMENT]] LAST","Print a numeric sequence.",
		"  -s, --separator STRING    separate values with STRING instead of newline\n"
		"  -w, --equal-width         pad values with leading zeroes to equal width\n",
		"FIRST and INCREMENT default to 1. Decimal and exponent forms are accepted."
	},{
		"setsid","[-c|--ctty] PROGRAM [ARG]...",
		"Run a program in a new session.",
		"  -c, --ctty                make standard input the controlling terminal\n",
		"A process-group leader is forked before creating the session."
	},{
		"sleep","DURATION...","Pause for the sum of the specified durations.",NULL,
		"A duration accepts the suffix s, m, h, or d; no suffix means seconds. "
		"Decimal and exponent forms are accepted."
	},{
		"sort","[OPTION]... [FILE]...","Sort input lines.",
		"  -b, --ignore-leading-blanks  ignore leading blanks in comparisons\n"
		"  -c, --check                  check whether input is sorted\n"
		"  -d, --dictionary-order       compare blanks and alphanumeric bytes only\n"
		"  -f, --ignore-case            fold lowercase to uppercase for comparison\n"
		"  -g, --general-numeric-sort   compare general numeric values\n"
		"  -h, --human-numeric-sort     compare numbers with human suffixes\n"
		"  -i, --ignore-nonprinting     ignore nonprinting bytes\n"
		"  -k, --key KEYDEF             compare using KEYDEF; at most eight keys\n"
		"  -M, --month-sort             compare three-letter month names\n"
		"  -n, --numeric-sort           compare numeric values\n"
		"  -o, --output FILE            write the result to FILE\n"
		"  -r, --reverse                reverse the comparison result\n"
		"  -s, --stable                 disable the final whole-line comparison\n"
		"  -t, --field-separator CHAR   use CHAR to separate fields\n"
		"  -u, --unique                 output only the first equal line\n"
		"  -V, --version-sort           compare version-number components\n"
		"  -z, --zero-terminated        use NUL instead of newline as delimiter\n",
		"KEYDEF is FIELD[.CHAR][FLAGS][,FIELD[.CHAR][FLAGS]], where FLAGS uses "
		"bdfirnghMV. With no FILE, or when FILE is -, read standard input."
	},{
		"stat","[-L|--dereference] [-c|--format FORMAT] FILE...",
		"Display file status.",
		"  -L, --dereference          follow symbolic links\n"
		"  -c, --format FORMAT        use FORMAT instead of the default display\n",
		"FORMAT directives:\n"
		"  %a octal permissions; %A symbolic mode; %b allocated blocks; %B 512\n"
		"  %d decimal device; %D hexadecimal device; %f raw mode; %F file type\n"
		"  %g group ID; %G root; %h link count; %i inode; %n name; %N quoted name\n"
		"  %s byte size; %t device major; %T device minor; %u user ID; %U root; %% %"
	},{
		"strings","[-fo] [-n LENGTH] [-t RADIX] [FILE]...",
		"Print printable byte strings in files.",
		"  -f, --print-file-name     prefix each string with its file name\n"
		"  -n, --bytes LENGTH        require at least LENGTH bytes; default is 4\n"
		"  -o                        print offsets in octal\n"
		"  -t, --radix RADIX         print offsets in o, d, or x\n",
		"Tabs are printable. With no FILE, or when FILE is -, read standard input."
	},{
		"tac","[FILE]...","Write files with their lines in reverse order.",NULL,
		"With no FILE, or when FILE is -, read standard input."
	},{
		"tail","[-NUM | -c N|--bytes N | -n N|--lines N] [FILE]...",
		"Print the last part of files.",
		"  -c, --bytes N            output the last N bytes\n"
		"  -n, --lines N            output the last N lines; default is 10\n"
		"  -NUM                     output the last NUM lines\n",
		"A count written as +N starts at byte or line N. With no FILE, or when "
		"FILE is -, read standard input."
	},{
		"tee","[-ai] [FILE]...","Copy standard input to files and standard output.",
		"  -a, --append             append instead of overwriting files\n"
		"  -i, --ignore-interrupts  ignore SIGINT\n",NULL
	},{
		"test","EXPRESSION","Evaluate a conditional expression.",
		"  -n STRING, -z STRING              test string length\n"
		"  -e|-b|-c|-d|-f|-h|-L|-p FILE     test file existence or type\n"
		"  -r|-s|-w|-x FILE, -t FD           test file attributes or a terminal\n"
		"  STRING =|==|!=|<|> STRING          compare strings\n"
		"  FILE -ef|-nt|-ot FILE             compare files\n"
		"  INTEGER -eq|-ne|-lt|-le|-gt|-ge INTEGER  compare integers\n"
		"  ! EXPR, EXPR -a EXPR, EXPR -o EXPR, ( EXPR )  combine expressions\n",
		"Exit status is 0 for true, 1 for false, and 2 for a syntax error."
	},{
		"[","EXPRESSION ]","Evaluate a bracketed conditional expression.",
		"  -n STRING, -z STRING              test string length\n"
		"  -e|-b|-c|-d|-f|-h|-L|-p FILE     test file existence or type\n"
		"  -r|-s|-w|-x FILE, -t FD           test file attributes or a terminal\n"
		"  STRING =|==|!=|<|> STRING          compare strings\n"
		"  FILE -ef|-nt|-ot FILE             compare files\n"
		"  INTEGER -eq|-ne|-lt|-le|-gt|-ge INTEGER  compare integers\n"
		"  ! EXPR, EXPR -a EXPR, EXPR -o EXPR, ( EXPR )  combine expressions\n",
		"The closing ] is required. Exit status is 0 for true, 1 for false, and "
		"2 for a syntax error."
	},{
		"touch","[-acm] FILE...","Create files that do not exist.",
		"  -a                        accepted compatibility option; no current effect\n"
		"  -c, --no-create          do not create missing files\n"
		"  -m                        accepted compatibility option; no current effect\n",
		"The current implementation does not update timestamps of existing files."
	},{
		"tr","[-cC] SET1 SET2\n"
		"       tr [-cC] -d SET1\n"
		"       tr [-cC] -s SET1\n"
		"       tr [-cC] -ds SET1 SET2",
		"Translate, delete, or squeeze input bytes.",
		"  -c, -C, --complement     use the complement of SET1\n"
		"  -d, --delete             delete bytes in SET1\n"
		"  -s, --squeeze-repeats    replace repeated selected bytes with one\n",
		"Translation requires SET2; -d does not. Combining -d and -s requires "
		"SET2. Sets support ranges, octal and \\a \\b \\f \\n \\r \\t \\v escapes, "
		"and POSIX byte classes. A short SET2 repeats its final byte."
	},{
		"truncate","[-c|--no-create] -s|--size SIZE FILE...","Set file sizes.",
		"  -c, --no-create          do not create missing files\n"
		"  -s, --size SIZE          set each FILE to SIZE bytes\n",
		"SIZE accepts k or K, M, and G binary suffixes, and KB, MB, and GB decimal "
		"suffixes. Relative sizes are not supported."
	},{
		"timeout","[-s|--signal SIGNAL] [-k|--kill-after DURATION] "
		"DURATION COMMAND [ARG]...","Run a command with a time limit.",
		"  -s, --signal SIGNAL      send SIGNAL at the time limit; default is TERM\n"
		"  -k, --kill-after DURATION  send KILL this long after the first signal\n",
		"Durations accept decimals, exponents, and s, m, h, or d; no suffix means "
		"seconds. Zero disables the initial timeout. SIGNAL is 0..64 or a supported "
		"name with an optional SIG prefix. Timeout returns 128 plus its signal, not 124."
	},{
		"true","","Return a successful status.",NULL,
		"Arguments other than --help are ignored."
	},{
		"uname","[-asnrvm]","Print system information.",
		"  -a, --all               print all supported fields\n"
		"  -s, --kernel-name       print the kernel name; this is the default\n"
		"  -n, --nodename          print the network node name\n"
		"  -r, --kernel-release    print the kernel release\n"
		"  -v, --kernel-version    print the kernel version\n"
		"  -m, --machine           print the machine architecture\n",NULL
	},{
		"uniq","[OPTION]... [INPUT [OUTPUT]]","Report adjacent repeated lines.",
		"  -c, --count             prefix lines with occurrence counts\n"
		"  -d, --repeated          output duplicate groups\n"
		"  -u, --unique            output groups occurring once\n"
		"  -i, --ignore-case       compare without case distinctions\n"
		"  -f, --skip-fields N     skip N fields before comparison\n"
		"  -s, --skip-chars N      skip N characters after skipped fields\n"
		"  -w, --check-chars N     compare at most N characters\n"
		"  -z, --zero-terminated   use NUL-delimited records\n",
		"INPUT defaults to standard input; OUTPUT defaults to standard output. "
		"The operand - selects the corresponding standard stream."
	},{
		"unlink","FILE","Remove one filesystem name.",NULL,
		"Exactly one FILE is required."
	},{
		"uptime","[-p|--pretty | -s|--since]","Show system uptime.",
		"  -p, --pretty            show weeks, days, hours, and minutes\n"
		"  -s, --since             show the boot date and time\n",
		"With no option, show the current time and elapsed uptime."
	},{
		"usleep","MICROSECONDS","Pause for a number of microseconds.",NULL,
		"MICROSECONDS is unsigned and at most UINT_MAX. Extra operands are currently "
		"ignored."
	},{
		"wc","[-clmw] [FILE]...","Count lines, words, and bytes.",
		"  -c, --bytes             print byte counts\n"
		"  -l, --lines             print newline counts\n"
		"  -m, --chars             print byte counts; multibyte characters are not counted\n"
		"  -w, --words             print whitespace-delimited word counts\n",
		"With no selection, print lines, words, and bytes. With no FILE, or when FILE "
		"is -, read standard input."
	},{
		"which","[-a|--all] COMMAND...","Locate executable commands in PATH.",
		"  -a, --all               print every matching executable\n",
		"Without -a, print the first match. A COMMAND containing / is checked directly."
	},{
		"yes","[STRING]...","Repeatedly write a line until output fails.",NULL,
		"STRING operands are joined with spaces. With no STRING, output y."
	},{NULL,NULL,NULL,NULL,NULL}
};
