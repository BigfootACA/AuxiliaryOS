/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_g[]={
	{
		"secaudit","[OPTION]...","Read security audit records.",
		"  -f, --file FILE          read FILE instead of the security log\n"
		"      --type TYPE          select records of TYPE\n"
		"      --allow              print candidate policy rules\n",NULL
	},{
		"dmesg","[OPTION]...","Display or control the kernel log buffer.",
		"  -c, --read-clear         display and then clear the log\n"
		"  -C, --clear              clear the log without displaying it\n"
		"  -l, --level=LIST         restrict output to comma-separated levels\n"
		"  -t, --notime             omit the kernel timestamp\n"
		"  -T, --ctime              print human-readable timestamps\n"
		"  -w, --follow             wait for new messages after existing output\n"
		"  -W, --follow-new         wait for new messages only\n"
		"      --version            output version information and exit\n",
		"LEVEL names are emerg, alert, crit, err, warn, notice, info, and debug."
	},{
		"halt","[OPTION]...","Halt the system.",
		"  -d, --no-wtmp            do not write a wtmp record\n"
		"  -f, --force              request the action directly\n"
		"  -n                       do not synchronize filesystems\n"
		"  -p, --poweroff           power off instead of halting\n"
		"  -w, --wtmp-only          perform no system transition\n"
		"      --halt               halt the machine\n"
		"      --reboot             reboot the machine\n"
		"      --no-wall            suppress wall messages\n",NULL
	},{
		"logger","[OPTION]... [MESSAGE]...","Enter messages into the system log.",
		"  -e, --skip-empty         ignore empty input lines\n"
		"  -f, --file=FILE          log each line from FILE\n"
		"  -i, --id[=ID]            include an identifier in the stderr copy\n"
		"      --no-act             process input without writing the log\n"
		"  -p, --priority=PRIO      use facility.level priority\n"
		"  -s, --stderr             also write messages to standard error\n"
		"  -S, --size=SIZE          limit the size of each record\n"
		"  -t, --tag=TAG            mark every line with TAG\n"
		"      --version            output version information and exit\n",
		"With no MESSAGE or --file, read standard input."
	},{
		"lscpu","[OPTION]...","Display CPU architecture information.",
		"  -a, --all                include all CPUs\n"
		"  -b, --online             include online CPUs\n"
		"  -e, --extended[=LIST]    print an extended CPU table\n"
		"  -J, --json               use JSON for the summary\n"
		"  -p, --parse[=LIST]       print a parseable CPU table\n"
		"  -x, --hex                print the online CPU set as a mask\n"
		"      --version            output version information and exit\n",
		"CPU identity is read from /proc/cpuinfo and uname."
	},{
		"mcookie","[OPTION]...","Generate a 128-bit hexadecimal magic cookie.",
		"  -f, --file=FILE          mix data from FILE into the cookie\n"
		"  -m, --max-size=SIZE      limit bytes read from the seed file\n"
		"  -v, --verbose            describe cookie generation\n"
		"      --version            output version information and exit\n",
		"Random input is obtained from /dev/urandom."
	},{
		"poweroff","[OPTION]...","Power off the system.",
		"  -d, --no-wtmp            do not write a wtmp record\n"
		"  -f, --force              request the action directly\n"
		"  -n                       do not synchronize filesystems\n"
		"  -w, --wtmp-only          perform no system transition\n"
		"      --halt               halt the machine\n"
		"  -p, --poweroff           power off the machine\n"
		"      --reboot             reboot the machine\n"
		"      --no-wall            suppress wall messages\n",NULL
	},{
		"reboot","[OPTION]... [ARG]","Reboot the system.",
		"  -d, --no-wtmp            do not write a wtmp record\n"
		"  -f, --force              request the action directly\n"
		"  -n                       do not synchronize filesystems\n"
		"  -w, --wtmp-only          perform no system transition\n"
		"      --halt               halt the machine\n"
		"  -p, --poweroff           power off the machine\n"
		"      --reboot             reboot the machine\n"
		"      --no-wall            suppress wall messages\n",
		"ARG is passed to the platform restart handler."
	},{
		"shutdown","[OPTION]... [TIME] [MESSAGE]...","Schedule a system transition.",
		"  -c                       cancel a scheduled shutdown\n"
		"  -H, --halt               halt the machine\n"
		"  -h, -P, --poweroff       power off the machine\n"
		"  -k                       warn without performing the transition\n"
		"  -r, --reboot             reboot the machine\n"
		"      --no-wall            suppress the console message\n"
		"      --show               show the scheduled transition\n",
		"TIME is now, +MINUTES, or HH:MM. Delayed transitions run in a child process."
	},{
		"tsort","[FILE]","Perform a topological sort.",
		"      --version            output version information and exit\n",
		"FILE contains whitespace-separated pairs describing ordering constraints.\n"
		"With no FILE, or when FILE is -, read standard input."
	},{
		"tty","[OPTION]...","Print the terminal connected to standard input.",
		"  -s, --silent, --quiet    print nothing; report status only\n"
		"      --version            output version information and exit\n",NULL
	},{
		"chmod","[-Rcfv] MODE FILE...","Change the permission bits of files.",
		"  -R                       change everything under each folder too\n"
		"  -c                       report each file whose mode changes\n"
		"  -f                       report no failures\n"
		"  -v                       report every file\n",
		"MODE is octal, or chmod-style u/g/o/a clauses such as u+x,go-w. Only a\n"
		"file's owner or root may change its mode; the group bits of a file with an\n"
		"access control list are its mask."
	},{
		"chown","[-Rfhv] [OWNER][:GROUP] FILE...","Change the owner and group of files.",
		"  -R                       change everything under each folder too\n"
		"  -f                       report no failures\n"
		"  -h                       change a symbolic link rather than its target\n"
		"  -v                       report every file\n",
		"OWNER and GROUP are names from /etc/passwd and /etc/group, or numbers.\n"
		"Only root gives a file to another user; its owner may give it to a group\n"
		"it is in. A program given away loses its set-user-id bit."
	},{
		"chgrp","[-Rfhv] GROUP FILE...","Change the group of files.",
		"  -R                       change everything under each folder too\n"
		"  -f                       report no failures\n"
		"  -h                       change a symbolic link rather than its target\n"
		"  -v                       report every file\n",
		"GROUP is a name from /etc/group or a number; a file's owner may give it\n"
		"only to a group it is in."
	},{
		"getfacl","[-ad] FILE...","Print the access control lists of files.",
		"  -a                       print only the access list\n"
		"  -d                       print only a folder's default list\n",
		"A file without a list prints the entries its mode stands for. Entries the\n"
		"mask narrows show what they are in effect."
	},{
		"setfacl","[-bkd] [-m ACL] [-x ACL] FILE...","Change the access control lists of files.",
		"  -m ACL                   add or change entries\n"
		"  -x ACL                   remove entries\n"
		"  -b                       remove every list\n"
		"  -k                       remove the default list\n"
		"  -d                       apply the entries to the default list\n",
		"ACL is a comma separated list of [d[efault]:]u[ser]:[USER]:PERMS,\n"
		"g[roup]:[GROUP]:PERMS, m[ask]::PERMS and o[ther]::PERMS entries, PERMS\n"
		"being rwx letters or one octal digit; -x takes them without PERMS. The\n"
		"mask becomes the union of the group class unless it is given."
	},{
		"more","[OPTION]... [FILE]...","Show text a screen at a time, going forward.",
		"  -d, --silent             say which keys go on and which quit\n"
		"  -n, --lines=NUMBER       lines a screen, fewer than the terminal has\n",
		"Keys: space the next screen, Enter the next line, d half a screen, b the\n"
		"screen before, /PATTERN a search, n the next match, = the line number,\n"
		":n and :p the next and the file before, h help, q quit. With no FILE,\n"
		"or when FILE is -, read standard input; keys come from the terminal.\n"
		"To anything but a terminal the text is copied through."
	},{
		"less","[OPTION]... [FILE]...","Show text a screen at a time, either way.",
		"  -F, --quit-if-one-screen write out what fits on one screen, and end\n"
		"  -i, --ignore-case        search without case, unless the pattern has capitals\n"
		"  -I, --IGNORE-CASE        search without case always\n"
		"  -N, --LINE-NUMBERS       number the lines\n"
		"  -R, --RAW-CONTROL-CHARS  show colours set by escape sequences\n"
		"  -S, --chop-long-lines    cut long lines at the edge rather than wrap them\n"
		"  -X, --no-init            accepted; the screen is never switched\n",
		"Keys: space or f a screen on, b one back, Enter or j a line on, k one back,\n"
		"d and u half a screen, g and G the first and the last line, /PATTERN and\n"
		"?PATTERN searches forward and back, n and N the next and the one before,\n"
		":n and :p other files, = where this is, h help, q quit. Arrows and the\n"
		"page keys work as well. Patterns are extended regular expressions."
	},{0},
};
