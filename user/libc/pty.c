/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * POSIX and BSD pseudo-terminal helpers over the Linux Unix98 PTY ABI.
 */

#include<errno.h>
#include<fcntl.h>
#include<pty.h>
#include<stdio.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<termios.h>
#include<unistd.h>

int posix_openpt(int flags){return open("/dev/ptmx",flags);}

int grantpt(int fd){
	unsigned number;
	/* devtmpfs has no credentials yet; creation already applies mode 0620. */
	return ioctl(fd,TIOCGPTN,&number);
}

int unlockpt(int fd){
	int unlocked=0;
	return ioctl(fd,TIOCSPTLCK,&unlocked);
}

int ptsname_r(int fd,char*buffer,size_t length){
	unsigned number;
	int needed;
	if(!buffer){errno=EINVAL;return EINVAL;}
	if(ioctl(fd,TIOCGPTN,&number)<0)return errno;
	needed=snprintf(buffer,length,"/dev/pts/%u",number);
	if(needed<0)return errno?:EIO;
	if((size_t)needed>=length){
		if(length)buffer[0]=0;
		errno=ERANGE;
		return ERANGE;
	}
	return 0;
}

char*ptsname(int fd){
	static char path[32];
	if(ptsname_r(fd,path,sizeof(path))!=0)return NULL;
	return path;
}

int openpty(
	int*master,int*slave,char*name,
	const struct termios*termios,const struct winsize*winsize
){
	char path[32];
	int m=-1,s=-1,saved;
	if(!master||!slave){errno=EINVAL;return -1;}
	m=posix_openpt(O_RDWR|O_NOCTTY|O_CLOEXEC);
	if(m<0)return -1;
	if(grantpt(m)<0||unlockpt(m)<0||ptsname_r(m,path,sizeof(path))!=0)
		goto fail;
	s=ioctl(m,TIOCGPTPEER,(uintn_t)(O_RDWR|O_NOCTTY|O_CLOEXEC));
	if(s<0&&(errno==ENOTTY||errno==EINVAL))
		s=open(path,O_RDWR|O_NOCTTY|O_CLOEXEC);
	if(s<0)goto fail;
	if(termios&&tcsetattr(s,TCSANOW,termios)<0)goto fail;
	if(winsize&&ioctl(s,TIOCSWINSZ,winsize)<0)goto fail;
	if(name)strcpy(name,path);
	*master=m,*slave=s;
	return 0;
fail:
	saved=errno;
	if(s>=0)close(s);
	close(m);
	errno=saved;
	return -1;
}

int login_tty(int fd){
	if(setsid()<0)return -1;
	if(ioctl(fd,TIOCSCTTY,(uintn_t)0)<0)return -1;
	if((fd!=STDIN_FILENO&&dup2(fd,STDIN_FILENO)<0)||
	   (fd!=STDOUT_FILENO&&dup2(fd,STDOUT_FILENO)<0)||
	   (fd!=STDERR_FILENO&&dup2(fd,STDERR_FILENO)<0))return -1;
	if(fd>STDERR_FILENO)close(fd);
	return 0;
}

pid_t forkpty(
	int*master,char*name,
	const struct termios*termios,const struct winsize*winsize
){
	int m,s,saved;
	pid_t child;
	if(!master){errno=EINVAL;return -1;}
	if(openpty(&m,&s,name,termios,winsize)<0)return -1;
	child=fork();
	if(child<0){
		saved=errno;
		close(s),close(m);
		errno=saved;
		return -1;
	}
	if(child==0){
		close(m);
		if(login_tty(s)<0)exit(127);
		return 0;
	}
	close(s);
	*master=m;
	return child;
}
