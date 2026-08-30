/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _PTY_H
#define _PTY_H

#include<stdint.h>
#include<termios.h>

#ifdef USER
extern int openpty(
	int *master,int *slave,char *name,
	const struct termios *termios,const struct winsize *winsize
);
extern pid_t forkpty(
	int *master,char *name,
	const struct termios *termios,const struct winsize *winsize
);
extern int login_tty(int fd);
#endif

#endif
