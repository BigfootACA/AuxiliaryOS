/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_KEXEC_H
#define _SYS_KEXEC_H

#include<linux/kexec.h>

#ifdef __cplusplus
extern "C"{
#endif

extern int kexec_load(unsigned long entry,unsigned long count,const struct kexec_segment*segments,unsigned long flags);
extern int kexec_file_load(int kernel_fd,int initrd_fd,unsigned long commandline_length,const char*commandline,unsigned long flags);

#ifdef __cplusplus
}
#endif
#endif
