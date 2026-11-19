/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _SYS_FILE_H
#define _SYS_FILE_H
#include<fcntl.h>
#ifdef __cplusplus
extern "C"{
#endif

extern int flock(int fd,int operation);

#ifdef __cplusplus
}
#endif
#endif
