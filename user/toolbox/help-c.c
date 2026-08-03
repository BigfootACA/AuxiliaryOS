/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_c[]={
	{
		"pstree","[-AgpsU] [PID|root]",
		"Display processes as a tree.",
		"  -A, --ascii               use ASCII line drawing characters\n"
		"  -g, --show-pgids          show PID and process group ID\n"
		"  -p, --show-pids           show PIDs after process names\n"
		"  -s, --show-parents        show the parent chain of the selected PID\n"
		"  -U, --unicode             use UTF-8 line drawing characters\n",
		"PID defaults to 1. The literal operand root displays every process tree."
	},{
		"pwd","[OPTION]...","Print the current working directory.",
		"  -L, --logical             use a valid PWD, preserving symbolic links\n"
		"  -P, --physical            resolve all symbolic links; this is the default\n",
		NULL
	},{
		"readlink","[OPTION]... FILE...",
		"Print symbolic link targets or canonical file names.",
		"  -f, --canonicalize        follow links; allow a missing final component\n"
		"  -e, --canonicalize-existing require every component to exist\n"
		"  -m, --canonicalize-missing allow components to be missing\n"
		"  -n, --no-newline          do not output trailing delimiters\n"
		"  -q, -s, --quiet, --silent suppress error diagnostics\n"
		"  -v, --verbose             report error diagnostics\n"
		"  -z, --zero                terminate output with NUL instead of newline\n",
		"Without -f, -e, or -m, each FILE must be a symbolic link."
	},{
		"rev","[OPTION]... [FILE]...","Reverse the characters in each input line.",
		"  -0, --zero              use NUL-delimited records\n"
		"  -h                      display this help and exit\n",
		"With no FILE, or when FILE is -, read standard input."
	},{
		"rm","[OPTION]... FILE...","Remove files or directory trees.",
		"  -f, --force               ignore nonexistent files and missing operands\n"
		"  -i                        ask before every removal\n"
		"  -I                        ask once before large or recursive removals\n"
		"      --interactive[=WHEN]  ask never, once, or always\n"
		"  -r, -R, --recursive       remove directories and their contents\n"
		"  -d, --dir                 remove empty directories\n"
		"  -v, --verbose             report removed paths\n"
		"      --preserve-root       refuse to remove / recursively; this is the default\n"
		"      --no-preserve-root    do not treat / specially\n"
		"      --version            output version information and exit\n",
		"Options may appear before or after FILE operands."
	},{
		"rmdir","[OPTION]... DIRECTORY...","Remove empty directories.",
		"      --ignore-fail-on-non-empty  ignore failures caused by nonempty directories\n"
		"  -p, --parents             remove DIRECTORY and its empty parent components\n"
		"  -v, --verbose             report every directory processed\n",
		NULL
	},{
		"seq","[OPTION]... [FIRST [INCREMENT]] LAST","Print a numeric sequence.",
		"  -f, --format FORMAT       use a printf-style floating-point format\n"
		"  -s, --separator STRING    separate values with STRING instead of newline\n"
		"  -w, --equal-width         pad values with leading zeroes to equal width\n",
		"FIRST and INCREMENT default to 1. Decimal and exponent forms are accepted.\n"
		"FORMAT must print one double using a, A, e, E, f, F, g, or G. It may also\n"
		"contain %%. --format and --equal-width are mutually exclusive."
	},{
		"setsid","[OPTION]... PROGRAM [ARG]...",
		"Run a program in a new session.",
		"  -c, --ctty                make standard input the controlling terminal\n"
		"  -f, --fork                always run PROGRAM in a child process\n"
		"  -h, --help                display this help and exit\n"
		"  -w, --wait                wait and return PROGRAM's exit status\n",
		"A process-group leader is forked before creating the session."
	},{
		"sleep","DURATION...","Pause for the sum of the specified durations.",NULL,
		"A duration accepts the suffix s, m, h, or d; no suffix means seconds. "
		"Decimal and exponent forms are accepted. Use -- before negative-looking operands."
	},{
		"sort","[OPTION]... [FILE]...","Sort input lines.",
		"  -b, --ignore-leading-blanks  ignore leading blanks in comparisons\n"
		"  -c, --check[=diagnose-first] check order and diagnose the first bad line\n"
		"  -C, --check=quiet, --check=silent\n"
		"                              check order without a diagnostic\n"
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
		"stat","[OPTION]... FILE...",
		"Display file status.",
		"  -L, --dereference          follow symbolic links\n"
		"  -c, --format FORMAT        use FORMAT and append a newline\n"
		"      --printf FORMAT        interpret escapes without adding a newline\n"
		"  -t, --terse                print information in terse form\n"
		"      --version              output version information and exit\n",
		"FORMAT directives:\n"
		"  %a octal permissions; %A symbolic mode; %b allocated blocks; %B 512\n"
		"  %d decimal device; %D hexadecimal device; %Hd/%Ld device major/minor\n"
		"  %f raw mode; %F file type; %o preferred I/O block size\n"
		"  %g group ID; %G group name; %h link count; %i inode; %n name; %N quoted name\n"
		"  %s byte size; %r/%R device type; %Hr/%Lr device type major/minor\n"
		"  %t/%T device type major/minor in hex; %u user ID; %U user name\n"
		"  %w/%W birth time; %x/%y/%z formatted access, modification, and change times\n"
		"  %X/%Y/%Z access, modification, and change seconds; %% %\n"
		"Numeric directives accept #, 0, -, +, space, width, and precision. Use\n"
		"--version to output version information and exit."
	},{
		"strings","[OPTION]... [FILE]...",
		"Print printable byte strings in files.",
		"  -a, --all                 scan the entire file\n"
		"  -e, --encoding CODE       select s/S 7/8-bit, b/l 16-bit, or B/L 32-bit\n"
		"  -f, --print-file-name     prefix each string with its file name\n"
		"  -n, --bytes LENGTH        require at least LENGTH bytes; default is 4\n"
		"  -o                        print offsets in octal\n"
		"  -s, --output-separator STRING  separate output strings with STRING\n"
		"  -t, --radix RADIX         print offsets in o, d, or x\n"
		"  -w, --include-all-whitespace  include every whitespace byte\n"
		"  -NUMBER                   use NUMBER as the minimum string length\n",
		"Tabs are printable by default. A bare - is an alias for --all. With no\n"
		"FILE, read standard input. Options may appear before or after FILE operands."
	},{
		"tac","[OPTION]... [FILE]...","Write files with their records in reverse order.",
		"  -b, --before            attach the separator before each record\n"
		"  -r, --regex             interpret the separator as a basic regular expression\n"
		"  -s, --separator=STRING  use STRING instead of newline as separator\n"
		"      --version           output version information and exit\n",
		"An empty literal separator selects NUL records; an empty regular expression\n"
		"is an error. With no FILE, or when FILE is -,\n"
		"read standard input."
	},{
		"tail","[-NUM | -c N|--bytes N | -n N|--lines N] [FILE]...",
		"Print the last part of files.",
		"  -c, --bytes N            output the last N bytes\n"
		"  -f, --follow             output appended data as each file grows\n"
		"  -n, --lines N            output the last N lines; default is 10\n"
		"      --pid PID            with -f, exit after all selected PIDs die\n"
		"  -NUM                     output the last NUM lines\n"
		"  -q, --quiet, --silent    never print file headers\n"
		"  -v, --verbose            always print file headers\n"
		"  -s, --sleep-interval N   sleep N seconds between follow checks\n"
		"  -z, --zero-terminated    use NUL as the line delimiter\n",
		"A count written as +N starts at byte or line N. With no FILE, or when "
		"FILE is -, read standard input. Counts accept decimal and binary suffixes."
	},{
		"tee","[OPTION]... [FILE]...","Copy standard input to files and standard output.",
		"  -a, --append             append instead of overwriting files\n"
		"  -i, --ignore-interrupts  ignore SIGINT\n"
		"  -p                       use warn-nopipe output error handling\n"
		"      --output-error[=MODE] select write error handling\n",
		"MODE is warn, warn-nopipe, exit, or exit-nopipe. With no MODE,\n"
		"warn-nopipe is used. Options may appear before or after FILE operands."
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
		"touch","[-c] FILE...","Create files that do not exist.",
		"  -c, --no-create          do not create missing files\n",NULL
	},{
		"tr","[-cC] SET1 SET2\n"
		"       tr [-cC] -d SET1\n"
		"       tr [-cC] -s SET1\n"
		"       tr [-cC] -ds SET1 SET2",
		"Translate, delete, or squeeze input bytes.",
		"  -c, -C, --complement     use the complement of SET1\n"
		"  -d, --delete             delete bytes in SET1\n"
		"  -s, --squeeze-repeats    replace repeated selected bytes with one\n"
		"  -t, --truncate-set1      truncate SET1 to the length of SET2\n",
		"Translation requires SET2; -d does not. Combining -d and -s requires "
		"SET2. Sets support ranges, POSIX byte classes, [CHAR*REPEAT], [=CHAR=],\n"
		"octal, and standard escapes. A short SET2 repeats its final byte."
	},{
		"truncate","OPTION... FILE...","Set file sizes.",
		"  -c, --no-create          do not create missing files\n"
		"  -o, --io-blocks         treat SIZE as a number of file IO blocks\n"
		"  -r, --reference FILE    base sizes on FILE\n"
		"  -s, --size SIZE          set each FILE to SIZE bytes\n",
		"SIZE accepts K through Q binary suffixes, decimal KB through QB suffixes,\n"
		"and binary KiB through QiB suffixes. Prefix SIZE with + or - to adjust, < or\n"
		"> to impose a limit, / to round down, or % to round up."
	},{
		"timeout","[OPTION]... "
		"DURATION COMMAND [ARG]...","Run a command with a time limit.",
		"  -f, --foreground          signal COMMAND rather than its process group\n"
		"  -s, --signal SIGNAL      send SIGNAL at the time limit; default is TERM\n"
		"  -k, --kill-after DURATION  send KILL this long after the first signal\n"
		"  -p, --preserve-status    return COMMAND's status after a timeout\n"
		"  -v, --verbose            report signals sent by timeout\n",
		"Durations accept decimals, exponents, and s, m, h, or d; no suffix means "
		"seconds; inf and infinity are accepted. Zero disables the initial timeout. "
		"SIGNAL is 0..64, a supported name, RTMIN+N, or RTMAX-N, with an optional "
		"SIG prefix. An expiration returns 124 unless status "
		"preservation is selected or KILL terminates the command."
	},{
		"true","","Return a successful status.",NULL,NULL
	},{
		"uname","[OPTION]...","Print system information.",
		"  -a, --all               print all supported fields\n"
		"  -i, --hardware-platform print the hardware platform\n"
		"  -s, --kernel-name       print the kernel name; this is the default\n"
		"  -n, --nodename          print the network node name\n"
		"  -o, --operating-system  print the operating system\n"
		"  -p, --processor         print the processor type\n"
		"  -r, --kernel-release    print the kernel release\n"
		"  -v, --kernel-version    print the kernel version\n"
		"  -m, --machine           print the machine architecture\n",NULL
	},{
		"uniq","[OPTION]... [INPUT [OUTPUT]]","Report adjacent repeated lines.",
		"  -c, --count             prefix lines with occurrence counts\n"
		"  -d, --repeated          output duplicate groups\n"
		"  -D                      output every line in duplicate groups\n"
		"      --all-repeated[=METHOD] output duplicate groups using METHOD\n"
		"      --group[=METHOD]    output all groups separated using METHOD\n"
		"  -u, --unique            output groups occurring once\n"
		"  -i, --ignore-case       compare without case distinctions\n"
		"  -f, --skip-fields N     skip N fields before comparison\n"
		"  -s, --skip-chars N      skip N characters after skipped fields\n"
		"  -w, --check-chars N     compare at most N characters\n"
		"  -z, --zero-terminated   use NUL-delimited records\n",
		"For --all-repeated, METHOD is none, prepend, or separate. For --group, it\n"
		"is separate, prepend, append, or both. INPUT defaults to standard input;\n"
		"OUTPUT defaults to standard output. The operand - selects the corresponding\n"
		"standard stream."
	},{
		"unlink","[--] FILE","Remove one filesystem name.",NULL,
		"Exactly one FILE is required. -- may appear before or after FILE; it ends\n"
		"option processing and permits FILE to begin with -."
	},{
		"uptime","[-p|--pretty | -s|--since]","Show system uptime.",
		"  -p, --pretty            show weeks, days, hours, and minutes\n"
		"  -s, --since             show the boot date and time\n",
		"With no option, show the current time and elapsed uptime."
	},{
		"usleep","[--] MICROSECONDS","Pause for a number of microseconds.",NULL,
		"MICROSECONDS is exactly one unsigned integer at most UINT_MAX."
	},{
		"wc","[OPTION]... [FILE]...","Count lines, words, characters, and bytes.",
		"  -c, --bytes             print byte counts\n"
		"  -m, --chars             print character counts\n"
		"  -l, --lines             print newline counts\n"
		"  -L, --max-line-length   print the maximum display width\n"
		"  -w, --words             print whitespace-delimited word counts\n"
		"      --debug             explain how each input is counted\n"
		"      --files0-from=FILE  read NUL-terminated input names from FILE\n"
		"      --total=WHEN        print totals for auto, always, only, or never\n"
		"      --version           output version information and exit\n",
		"Counts are always printed in line, word, character, byte, and maximum-width\n"
		"order. With no selection, print lines, words, and bytes. With no FILE, or\n"
		"when FILE is -, read standard input. Use --version to output version\n"
		"information and exit."
	},{
		"which","[OPTION]... COMMAND...","Locate executable commands in PATH.",
		"  -a, --all               print every matching executable\n"
		"      --skip-dot          skip PATH entries beginning with .\n"
		"      --show-dot          show ./ instead of expanding it to the current directory\n"
		"      --skip-tilde        skip PATH entries beneath HOME\n"
		"      --show-tilde        replace a HOME prefix with ~ in output\n",
		"Without -a, print the first match. A COMMAND containing / is checked directly.\n"
		"Options may appear before or after COMMAND operands."
	},{
		"yes","[STRING]...","Repeatedly write a line until output fails.",NULL,
		"STRING operands are joined with spaces. With no STRING, output y."
	},{NULL,NULL,NULL,NULL,NULL}
};
