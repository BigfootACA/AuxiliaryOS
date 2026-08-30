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
#define TIOCSCTTY  0x540E
#define TIOCGPGRP  0x540F
#define TIOCSPGRP  0x5410
#define TIOCOUTQ   0x5411
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define FIONREAD   0x541B
#define TIOCINQ    FIONREAD
#define TIOCNOTTY  0x5422
#define TIOCGSID   0x5429
#define TIOCGPTN   0x80045430
#define TIOCSPTLCK 0x40045431
#define TIOCGPTLCK 0x80045439
#define TIOCSIG    0x40045436
#define TIOCGPTPEER 0x5441
#define TCFLSH     0x540B

#define TCIFLUSH   0
#define TCOFLUSH   1
#define TCIOFLUSH  2

#define IGNBRK 0000001
#define BRKINT 0000002
#define PARMRK 0000010
#define ISTRIP 0000040
#define IGNCR  0000200
#define ICRNL  0000400
#define INLCR  0000100
#define IXON   0002000
#define IXANY  0004000
#define IXOFF  0010000
#define OPOST  0000001
#define ONLCR  0000004
#define CBAUD  0010017
#define CSIZE  0000060
#define CS8    0000060
#define PARENB 0000400
#define CREAD  0000200
#define HUPCL  0002000
#define CLOCAL 0004000
#define CRTSCTS 020000000000
#define B0       0000000
#define B50      0000001
#define B75      0000002
#define B110     0000003
#define B134     0000004
#define B150     0000005
#define B200     0000006
#define B300     0000007
#define B600     0000010
#define B1200    0000011
#define B1800    0000012
#define B2400    0000013
#define B4800    0000014
#define B9600    0000015
#define B19200   0000016
#define B38400   0000017
#define B57600   0010001
#define B115200  0010002
#define B230400  0010003
#define B460800  0010004
#define B500000  0010005
#define B576000  0010006
#define B921600  0010007
#define B1000000 0010010
#define B1152000 0010011
#define B1500000 0010012
#define B2000000 0010013
#define B2500000 0010014
#define B3000000 0010015
#define B3500000 0010016
#define B4000000 0010017
#define ISIG   0000001
#define ICANON 0000002
#define ECHO   0000010
#define ECHOE  0000020
#define ECHOK  0000040
#define ECHONL 0000100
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
extern speed_t cfgetispeed(const struct termios*t);
extern speed_t cfgetospeed(const struct termios*t);
extern int cfsetispeed(struct termios*t,speed_t speed);
extern int cfsetospeed(struct termios*t,speed_t speed);
extern int cfsetspeed(struct termios*t,speed_t speed);
extern void cfmakeraw(struct termios*t);
extern int tcgetattr(int fd,struct termios*t);
extern int tcsetattr(int fd,int action,const struct termios*t);
extern pid_t tcgetpgrp(int fd);
extern int tcsetpgrp(int fd,pid_t pgid);
extern int tcflush(int fd,int queue);
#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2
#endif

#endif
