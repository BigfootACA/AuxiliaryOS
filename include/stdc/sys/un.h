/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_UN_H
#define _SYS_UN_H
#include<sys/socket.h>

/* Linux keeps the complete Unix-domain address at 110 bytes. */
#define UNIX_PATH_MAX 108

struct sockaddr_un{
	sa_family_t sun_family;
	char sun_path[UNIX_PATH_MAX];
};

#endif
