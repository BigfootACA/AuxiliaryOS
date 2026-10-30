/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_UIO_H
#define _SYS_UIO_H
#include<stddef.h>
#include<stdint.h>

struct iovec{
	void*iov_base;
	size_t iov_len;
};

#ifdef USER
extern ssize_t readv(int fd,const struct iovec*iov,int iovcnt);
extern ssize_t writev(int fd,const struct iovec*iov,int iovcnt);
extern ssize_t preadv(int fd,const struct iovec*iov,int iovcnt,off_t offset);
extern ssize_t pwritev(int fd,const struct iovec*iov,int iovcnt,off_t offset);
#endif
#endif
