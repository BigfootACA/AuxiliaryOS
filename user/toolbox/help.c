/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct toolbox_help{
	const char*name;
	const char*usage;
	const char*summary;
}toolbox_help;

static const toolbox_help help_entries[]={
	{"arch","","Print the machine architecture."},
	{"base64","[-d] [-w COLS] [FILE]","Encode or decode Base64 data."},
	{"basename","NAME [SUFFIX]","Strip directory and optional suffix from NAME."},
	{"cat","[-u] [FILE]...","Copy files or standard input to standard output."},
	{"clear","","Clear the terminal screen."},
	{"cmp","[-l|-s] [-n LIMIT] FILE1 [FILE2 [SKIP1 [SKIP2]]]","Compare two files byte by byte."},
	{"comm","[-123] FILE1 FILE2","Compare two sorted files in three columns."},
	{"cp","[-afRr] SOURCE... DEST","Copy files and directory trees."},
	{"crc32","[FILE]...","Calculate CRC-32 checksums."},
	{"cut","[-n] (-b LIST | -c LIST | -f LIST [-d CHAR] [-s]) [FILE]...","Select bytes, characters, or fields from lines."},
	{"date","[-uR] [-I[FORMAT]] [-d DATE] [-D FORMAT] [-r FILE] [+FORMAT]","Display or parse dates and times."},
	{"dirname","NAME","Strip the last component from NAME."},
	{"echo","[-neE] [STRING]...","Write arguments to standard output."},
	{"env","[-i] [-u NAME] [NAME=VALUE]... [COMMAND [ARG]...]","Run a command in a modified environment."},
	{"false","","Return an unsuccessful status."},
	{"fold","[-bs] [-w WIDTH] [FILE]...","Wrap input lines to a selected width."},
	{"getty","[-Lhinw] [-f ISSUE] [-l LOGIN] BAUD TTY [TERM]","Open and initialize a terminal line."},
	{"grep","[-EFGHchinqsv] (-e PATTERN... | PATTERN) [FILE]...","Print lines matching a pattern."},
	{"head","[-c N|-n N] [FILE]...","Print the first part of files."},
	{"kill","[-s SIGNAL|-SIGNAL] PID... | -l [SIGNAL]","Send a signal or list signal names."},
	{"killall","[-q] [-s SIGNAL|-SIGNAL] NAME... | -l","Signal processes selected by name."},
	{"ln","-s [-fn] TARGET... LINK_NAME","Create symbolic links."},
	{"login","[-p] [USER]","Start a login session."},
	{"ls","[-1AaCdlFx] [-w WIDTH] [--format=FORMAT] [--width=WIDTH] [FILE]...","List directory contents."},
	{"mkdir","[-p] [-m MODE] DIRECTORY...","Create directories."},
	{"mktemp","[-dqu] [-p DIRECTORY|-t] [TEMPLATE]","Create a temporary file or directory."},
	{"mknod","[-m MODE] NAME (b|c|u) MAJOR MINOR","Create a block or character device node."},
	{"mv","[-f] SOURCE... DEST","Move or rename files."},
	{"nl","[-b STYLE] [-i N] [-s STRING] [-v N] [-w N] [FILE]","Number input lines."},
	{"nohup","COMMAND [ARG]...","Run a command immune to hangups."},
	{"paste","[-s] [-d LIST] [FILE]...","Merge corresponding or serial input lines."},
	{"pidof","[-s] [-o PID] NAME...","Find process IDs by program name."},
	{"printf","FORMAT [ARGUMENT]...","Format and print arguments."},
	{"printenv","[NAME]...","Print environment variables."},
	{"ps","[-f|-ef|-w|w]","Report process status."},
	{"pstree","[-p] [PID|USER]","Display processes as a tree."},
	{"pwd","[-LP]","Print the current working directory."},
	{"readlink","[-n] FILE","Print a symbolic link target."},
	{"rev","[FILE]...","Reverse characters in each input line."},
	{"rm","[-fRr] FILE...","Remove files or directory trees."},
	{"rmdir","[-p] DIRECTORY...","Remove empty directories."},
	{"seq","[-w] [-s STRING] [FIRST [INCREMENT]] LAST","Print a numeric sequence."},
	{"setsid","[-c] PROGRAM [ARG]...","Run a program in a new session."},
	{"sleep","DURATION...","Pause for a duration."},
	{"sort","[-bcdfghiMnrstuVz] [-k KEY] [-o FILE] [-t CHAR] [FILE]...","Sort input lines."},
	{"stat","[-L] [-c FORMAT] FILE...","Display file status."},
	{"strings","[-fo] [-n LENGTH] [-t RADIX] [FILE]...","Print printable strings in files."},
	{"tac","[FILE]...","Print files with lines in reverse order."},
	{"tail","[-c N|-n N] [FILE]...","Print the last part of files."},
	{"tee","[-ai] [FILE]...","Copy standard input to files and standard output."},
	{"test","EXPRESSION","Evaluate a conditional expression."},
	{"[","EXPRESSION ]","Evaluate a bracketed conditional expression."},
	{"touch","[-acm] FILE...","Update file timestamps or create files."},
	{"tr","[-cCds] SET1 [SET2]","Translate, delete, or squeeze characters."},
	{"truncate","[-c] -s SIZE FILE...","Set file sizes."},
	{"timeout","[-s SIGNAL] [-k DURATION] DURATION COMMAND [ARG]...","Run a command with a time limit."},
	{"true","","Return a successful status."},
	{"uname","[-asnrvm]","Print system information."},
	{"uniq","[-cduiz] [-f N] [-s N] [-w N] [INPUT [OUTPUT]]","Report or omit adjacent repeated lines."},
	{"unlink","FILE","Remove one filesystem name."},
	{"uptime","[-p|-s|--pretty|--since]","Show how long the system has been running."},
	{"usleep","MICROSECONDS","Pause for a number of microseconds."},
	{"wc","[-clmw] [FILE]...","Count lines, words, characters, and bytes."},
	{"which","[-a] COMMAND...","Locate commands in PATH."},
	{"yes","[STRING]...","Repeat a line until output fails."},
};

int toolbox_print_help(const char*name){
	for(size_t i=0;i<ARRAY_SIZE(help_entries);i++){
		const toolbox_help*help=&help_entries[i];
		if(strcmp(name,help->name))continue;
		printf("Usage: %s%s%s\n\n%s\n\n"
		       "      --help  display this help and exit\n",
			help->name,*help->usage?" ":"",help->usage,help->summary);
		return 0;
	}
	return -1;
}
