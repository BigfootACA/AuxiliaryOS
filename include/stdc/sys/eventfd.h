/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_EVENTFD_H
#define _SYS_EVENTFD_H
#include<stdint.h>
#include<fcntl.h>

typedef uint64_t eventfd_t;

// a read takes one rather than all of the count
#define EFD_SEMAPHORE 1
#define EFD_NONBLOCK  O_NONBLOCK
#define EFD_CLOEXEC   O_CLOEXEC

#ifdef USER
extern int eventfd(unsigned initval,int flags);
extern int eventfd_read(int fd,eventfd_t*value);
extern int eventfd_write(int fd,eventfd_t value);
#endif

#endif
