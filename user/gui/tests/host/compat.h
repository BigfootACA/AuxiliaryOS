/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_TESTS_HOST_COMPAT_H
#define AUXILIARYOS_TESTS_HOST_COMPAT_H

#include<sys/types.h>

/* The hosted libc has no declaration for this kernel directory syscall. */
extern ssize_t getdents64(int fd,void*buffer,size_t length);

#endif
