/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"help.h"

const toolbox_help toolbox_help_g[]={
	{
		"dmesg","[OPTION]...","Display or control the kernel log buffer.",
		"  -c, --read-clear         display and then clear the log\n"
		"  -C, --clear              clear the log without displaying it\n"
		"  -l, --level=LIST         restrict output to comma-separated levels\n"
		"  -t, --notime             omit the kernel timestamp\n"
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
		"logger","[OPTION]... [MESSAGE]...","Enter messages into the kernel log.",
		"  -e, --skip-empty         ignore empty input lines\n"
		"  -f, --file=FILE          log each line from FILE\n"
		"  -i, --id[=ID]            include a process identifier\n"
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
	},{0},
};
