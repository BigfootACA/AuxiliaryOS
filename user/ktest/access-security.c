/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

static bool denial_boot(void)
{
	char line[1024];
	int fd = open("/proc/cmdline", O_RDONLY);
	if (fd < 0) return false;
	ssize_t length = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (length <= 0) return false;
	line[length] = 0;
	return strstr(line, "security_test=yes") != NULL;
}

static void security_hooks(void)
{
	if (!denial_boot()) return;
	char original[16] = {0};
	struct timespec time;
	int nice=getpriority(PRIO_PROCESS,0);
	uid_t uid=getuid(),euid=geteuid();
	int sock=socket(AF_INET,SOCK_DGRAM,0);
	struct sockaddr_in address={.sin_family=AF_INET};
	ktest_check(sock>=0,"LSM: create socket for bind veto");
	ktest_check(prctl(PR_GET_NAME, original, 0, 0, 0) == 0,
		"LSM: save caller name");
	ktest_check(clock_gettime(CLOCK_REALTIME, &time) == 0,
		"LSM: read clock for capability denial");
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == 0,
		"LSM: clock mutation is permitted before the veto");
	ktest_check(kill(getpid(),0)==0 && setpriority(PRIO_PROCESS,0,nice)==0 &&
		setuid(uid)==0,"LSM: task operations are permitted before veto");
	char path[80];
	snprintf(path,sizeof(path),"/tmp/lsm-create-%u",(unsigned)getpid());
	unlink(path);
	int file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file>=0,"LSM: file creation permitted before veto");
	if(file>=0)close(file);
	unlink(path);
	ktest_check(prctl(PR_SET_NAME, "lsm-deny", 0, 0, 0) == 0,
		"LSM: select ktest denial identity");
	errno = 0;
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == -1 && errno == EPERM,
		"LSM: capable veto reaches clock_settime");
	errno=0;
	ktest_check(kill(getpid(),0)==-1 && errno==EACCES,
		"LSM: task_kill veto reaches kill");
	errno=0;
	ktest_check(setpriority(PRIO_PROCESS,0,nice)==-1 && errno==EACCES &&
		getpriority(PRIO_PROCESS,0)==nice,"LSM: setnice veto preserves priority");
	errno=0;
	ktest_check(setuid(uid)==-1 && errno==EACCES && getuid()==uid && geteuid()==euid,
		"LSM: credential veto preserves identity");
	errno=0;
	file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file==-1&&errno==EACCES,"LSM: inode_create veto reaches open O_CREAT");
	if(file>=0)close(file);
	ktest_check(access(path,F_OK)==-1&&errno==ENOENT,"LSM: denied creation leaves no inode");
	errno=0;
	ktest_check(bind(sock,(struct sockaddr*)&address,sizeof(address))==-1&&errno==EACCES,
		"LSM: socket_bind veto reaches bind");
	ktest_check(prctl(PR_SET_NAME, original, 0, 0, 0) == 0,
		"LSM: restore caller name");
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == 0,
		"LSM: clock mutation is permitted after the veto");
	ktest_check(kill(getpid(),0)==0 && setpriority(PRIO_PROCESS,0,nice)==0 &&
		setuid(uid)==0,"LSM: task operations recover after veto");
	file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file>=0,"LSM: file creation recovers after veto");
	if(file>=0)close(file);
	unlink(path);
	ktest_check(bind(sock,(struct sockaddr*)&address,sizeof(address))==0,
		"LSM: denied bind leaves socket unbound");
	if(sock>=0)close(sock);
}

KTEST_ACCESS(security_hooks_test, "security-hooks", security_hooks);
