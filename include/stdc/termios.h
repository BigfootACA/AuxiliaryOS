/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux compatible terminal ABI
 *
 */

#ifndef _TERMIOS_H
#define _TERMIOS_H
#include<stdint.h>

#define NCCS 19
typedef uint8_t cc_t;
typedef uint32_t speed_t;
typedef uint32_t tcflag_t;

struct termios{
	tcflag_t c_iflag;
	tcflag_t c_oflag;
	tcflag_t c_cflag;
	tcflag_t c_lflag;
	cc_t c_line;
	cc_t c_cc[NCCS];
};

struct winsize{
	uint16_t ws_row;
	uint16_t ws_col;
	uint16_t ws_xpixel;
	uint16_t ws_ypixel;
};

static_assert(sizeof(struct termios)==36,"aarch64 termios ABI size mismatch");
static_assert(sizeof(struct winsize)==8,"aarch64 winsize ABI size mismatch");

#define TCGETS     0x5401
#define TCSETS     0x5402
#define TCSETSW    0x5403
#define TCSETSF    0x5404
#define TIOCGWINSZ 0x5413
#define TIOCSCTTY  0x540E
#define TIOCGPGRP  0x540F
#define TIOCSPGRP  0x5410

#define IGNBRK 0000001
#define BRKINT 0000002
#define ICRNL  0000400
#define IXON   0002000
#define OPOST  0000001
#define ONLCR  0000004
#define CS8    0000060
#define CREAD  0000200
#define HUPCL  0002000
#define CLOCAL 0004000
#define ISIG   0000001
#define ICANON 0000002
#define ECHO   0000010
#define ECHOE  0000020
#define ECHOK  0000040
#define IEXTEN 0100000
#define TOSTOP 0000400

#define VINTR    0
#define VQUIT    1
#define VERASE   2
#define VKILL    3
#define VEOF     4
#define VTIME    5
#define VMIN     6
#define VSTART   8
#define VSTOP    9
#define VSUSP   10

#ifdef USER
extern int tcgetattr(int fd,struct termios*t);
extern int tcsetattr(int fd,int action,const struct termios*t);
extern pid_t tcgetpgrp(int fd);
extern int tcsetpgrp(int fd,pid_t pgid);
#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2
#endif

#endif
