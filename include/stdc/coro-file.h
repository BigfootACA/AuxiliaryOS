/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_FILE_H
#define _CORO_FILE_H
#include<coro.h>
#include<netdb.h>

extern ssize_t coro_pread(int fd,void*buffer,size_t size,off_t offset,coro_deadline deadline);
extern int coro_sendfile(coro_fd*out,int input,off_t*offset,size_t size,
	coro_deadline deadline,size_t*committed);
extern int coro_resolve(const char*name,const char*service,const struct addrinfo*hints,
	struct addrinfo**out,int*resolver_error,coro_deadline deadline);
extern int coro_nameinfo(const struct sockaddr*address,socklen_t length,
	char*host,size_t host_size,char*service,size_t service_size,int flags,
	int*resolver_error,coro_deadline deadline);
#endif
