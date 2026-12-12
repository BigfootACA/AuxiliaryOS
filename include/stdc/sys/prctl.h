/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_PRCTL_H
#define _SYS_PRCTL_H

#define PR_SET_PDEATHSIG        1
#define PR_GET_PDEATHSIG        2
#define PR_GET_DUMPABLE         3
#define PR_SET_DUMPABLE         4
#define PR_SET_KEEPCAPS         8
#define PR_GET_KEEPCAPS         7
#define PR_SET_NAME            15
#define PR_GET_NAME            16
#define PR_GET_SECCOMP         21
#define PR_SET_SECCOMP         22
#define PR_CAPBSET_READ 23
#define PR_CAPBSET_DROP 24
#define PR_SET_SECUREBITS 28
#define PR_GET_SECUREBITS 27
#define PR_SET_CHILD_SUBREAPER 36
#define PR_GET_CHILD_SUBREAPER 37
#define PR_SET_NO_NEW_PRIVS    38
#define PR_GET_NO_NEW_PRIVS    39
#define PR_AUX_SET_EXEC_ROLE   0x415801
#define PR_AUX_SET_APP_IDENTITY 0x415802
#define PR_AUX_GRANT_ADMIN     1
#define PR_AUX_GRANT_ACCESSIBILITY 2
#define PR_AUX_GRANT_APP_EVENTS 4
#define AUX_ROLE_NONE          0
#define AUX_ROLE_SERVICE       1
#define AUX_ROLE_ADMIN         2
#define AUX_ROLE_MANAGER       3
#define AUX_ROLE_ACCESSIBILITY 4
#define PR_CAP_AMBIENT         47
#define PR_CAP_AMBIENT_IS_SET  1
#define PR_CAP_AMBIENT_RAISE   2
#define PR_CAP_AMBIENT_LOWER   3
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#define PR_SVE_SET_VL          50
#define PR_SVE_GET_VL          51

#define SECBIT_NOROOT (1U << 0)
#define SECBIT_NOROOT_LOCKED (1U << 1)
#define SECBIT_NO_SETUID_FIXUP (1U << 2)
#define SECBIT_NO_SETUID_FIXUP_LOCKED (1U << 3)
#define SECBIT_KEEP_CAPS (1U << 4)
#define SECBIT_KEEP_CAPS_LOCKED (1U << 5)
#define SECBIT_NO_CAP_AMBIENT_RAISE (1U << 6)
#define SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED (1U << 7)

#ifdef USER
#include<errno.h>
#include<fcntl.h>
#include<string.h>
#include<unistd.h>
extern int prctl(int option,...);

/*
 * This process's role as its status says it, such as "admin" or "service sshd":
 * the whole file is read, and only a line of its own counts, so neither a long
 * Groups line nor a task name can hide or fake it. 0, or -1 with no role read.
 * Not inlined: the status buffer must not grow the frame of every caller.
 */
static __attribute__((noinline)) int aux_role_text(char*out,size_t size){
	char text[3072],*at;
	size_t used=0,length;
	long n;
	int fd=open("/proc/self/status",O_RDONLY|O_CLOEXEC);
	if(fd<0||!size)return -1;
	while(used<sizeof(text)-1&&(n=(long)read(fd,text+used,sizeof(text)-1-used))>0)used+=(size_t)n;
	close(fd);
	text[used]=0;
	if(!(at=strstr(text,"\nAuxRole:\t")))return -1;
	at+=10;
	length=strcspn(at,"\n");
	if(length>=size)length=size-1;
	memcpy(out,at,length);
	out[length]=0;
	return 0;
}

/* Whether this process holds the admin role now. */
static inline int aux_role_is_admin(void){
	char role[96];
	return !aux_role_text(role,sizeof(role))&&!strcmp(role,"admin");
}

/*
 * Ends the admin grant of a service that holds it, and keeps the service: the
 * role asked for again, without the grant. A process that is no service holds
 * no grant to end. 0, or -1 with errno.
 */
static inline int aux_drop_admin_grant(void){
	char role[96];
	if(aux_role_text(role,sizeof(role))<0)return -1;
	if(strncmp(role,"service ",8))return 0;
	return prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,role+8,0,0);
}

/*
 * What a worker that serves a session keeps once it knows whose session it is:
 * root keeps what it holds. For anyone else a service loses its admin grant and
 * stays that service, and any other role, admin included, becomes none, since a
 * worker with no service manager has no grant to lose and the role itself is
 * what it must not keep. 0, or -1 with errno.
 */
static inline int aux_drop_admin_for_user(unsigned uid){
	char role[96];
	if(!uid)return 0;
	if(aux_role_text(role,sizeof(role))<0)return -1;
	if(!strncmp(role,"service ",8))return aux_drop_admin_grant();
	if(!strcmp(role,"none"))return 0;
	return prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0);
}

/*
 * The exec role of a shell a service opens for the user it just became:
 * root gets admin when the caller holds the admin grant or already is admin,
 * anyone else, and root without either, gets none. 0 or -1 with errno.
 */
static inline int aux_exec_role_for_user(unsigned uid){
	if(!uid){
		if(!prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0))return 0;
		if(aux_role_is_admin())return 0;
	}
	return prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0);
}

/*
 * A session's dumpability, once its ids are set. A service role still held
 * refuses PR_SET_DUMPABLE until exec, and the shell may make itself dumpable
 * then, so that refusal is no failure on the root path.
 */
static inline int aux_session_dumpable(unsigned uid,int exec_follows){
	int saved;
	if(prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL)>=0)return 0;
	saved=errno;
	return saved==EPERM&&exec_follows&&!uid?0:-1;
}

/*
 * A session's role and dumpability, once its ids are set. A caller that
 * changes its supplementary groups asks aux_exec_role_for_user first: that
 * ends its service role and with it the admin grant.
 */
static inline int aux_session_setup(unsigned uid,int exec_follows){
	if(aux_exec_role_for_user(uid)<0)return -1;
	return aux_session_dumpable(uid,exec_follows);
}

/*
 * What login does for the account it authenticated: only uid 0 keeps or gets
 * admin, anyone else drops it first and then becomes that account with no
 * group of the caller's left. An id of -1 asks setres[gu]id to keep the old
 * one, so it names no account.
 */
static inline int aux_login_session(unsigned uid,unsigned gid){
	if(uid==(unsigned)-1||gid==(unsigned)-1){errno=EINVAL;return -1;}
	if(uid&&prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)return -1;
	if(uid&&(setgroups(0,NULL)<0||setresgid(gid,gid,gid)<0||setresuid(uid,uid,uid)<0))return -1;
	return aux_session_setup(uid,1);
}
#endif

#endif
