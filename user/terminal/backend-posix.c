/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<fcntl.h>
#include<pty.h>
#include<signal.h>
#include<sys/ioctl.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<unistd.h>

/*
 * The launcher grants the application CAP_SYS_ADMIN for its shell. Started any
 * other way it holds no grant to pass on, and the command keeps what exec gives it.
 */
static int terminal_posix_delegate(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	if(capget(&header,data)<0)return -1;
	if(!(data[0].inheritable&(1U<<CAP_SYS_ADMIN)))return 0;
	if(setenv("AUXILIARYOS_TERMINAL_ADMIN_CHILD","1",1)<0)return -1;
	return prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_RAISE,CAP_SYS_ADMIN,0,0);
}

static pid_t terminal_posix_spawn(
	void*opaque,int*master,const struct winsize*winsize,
	const char*path,char*const argv[]
){
	pid_t child;
	int flags,saved;
	(void)opaque;
	child=forkpty(master,NULL,NULL,winsize);
	if(child<0)return -1;
	if(!child){
		if(terminal_posix_delegate()<0)_exit(126);
		execvp(path,argv);
		_exit(127);
	}
	flags=fcntl(*master,F_GETFL);
	if(flags>=0&&fcntl(*master,F_SETFL,flags|O_NONBLOCK)>=0)return child;
	saved=errno;
	(void)kill(child,SIGKILL);
	while(waitpid(child,NULL,0)<0&&errno==EINTR);
	(void)close(*master),*master=-1;
	errno=saved;
	return -1;
}

static ssize_t terminal_posix_read(
	void*opaque,int fd,void*buffer,size_t length
){
	(void)opaque;
	return read(fd,buffer,length);
}

static ssize_t terminal_posix_write(
	void*opaque,int fd,const void*buffer,size_t length
){
	(void)opaque;
	return write(fd,buffer,length);
}

static int terminal_posix_resize(
	void*opaque,int fd,const struct winsize*winsize
){
	(void)opaque;
	return ioctl(fd,TIOCSWINSZ,winsize);
}

static int terminal_posix_close(void*opaque,int fd){
	(void)opaque;
	return close(fd);
}

static int terminal_posix_poll(
	void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms
){
	(void)opaque;
	return poll(fds,count,timeout_ms);
}

static pid_t terminal_posix_wait(
	void*opaque,pid_t child,int*status,int options
){
	(void)opaque;
	return waitpid(child,status,options);
}

static int terminal_posix_signal_group(
	void*opaque,pid_t group,int signal_number
){
	(void)opaque;
	if(group<=0){errno=EINVAL;return -1;}
	return kill(-group,signal_number);
}

const terminal_backend_ops terminal_posix_backend={
	.spawn=terminal_posix_spawn,
	.read=terminal_posix_read,
	.write=terminal_posix_write,
	.resize=terminal_posix_resize,
	.close=terminal_posix_close,
	.poll=terminal_posix_poll,
	.wait=terminal_posix_wait,
	.signal_group=terminal_posix_signal_group,
	.open_serial=terminal_serial_open,
};
