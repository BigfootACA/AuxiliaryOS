/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_NET_UNIX_H
#define _KERNEL_NET_UNIX_H

typedef struct socket socket;
typedef struct socket_operations socket_operations;

extern int unix_socket_create(socket*sock,int protocol);
extern const socket_operations unix_operations;

#endif
