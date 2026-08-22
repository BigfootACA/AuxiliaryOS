/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef _SYS_IOCTL_H
#define _SYS_IOCTL_H

#include<linux/sockios.h>

/* Linux-compatible ioctl command encoding. */
#define _IOC_NRBITS   8
#define _IOC_TYPEBITS 8
#define _IOC_SIZEBITS 14
#define _IOC_DIRBITS  2

#define _IOC_NRMASK   ((1U<<_IOC_NRBITS)-1)
#define _IOC_TYPEMASK ((1U<<_IOC_TYPEBITS)-1)
#define _IOC_SIZEMASK ((1U<<_IOC_SIZEBITS)-1)
#define _IOC_DIRMASK  ((1U<<_IOC_DIRBITS)-1)

#define _IOC_NRSHIFT   0
#define _IOC_TYPESHIFT (_IOC_NRSHIFT+_IOC_NRBITS)
#define _IOC_SIZESHIFT (_IOC_TYPESHIFT+_IOC_TYPEBITS)
#define _IOC_DIRSHIFT  (_IOC_SIZESHIFT+_IOC_SIZEBITS)

#define _IOC_NONE  0U
#define _IOC_WRITE 1U
#define _IOC_READ  2U

#define _IOC(dir,type,nr,size) ( \
	((unsigned long)(dir)<<_IOC_DIRSHIFT)| \
	((unsigned long)(type)<<_IOC_TYPESHIFT)| \
	((unsigned long)(nr)<<_IOC_NRSHIFT)| \
	((unsigned long)(size)<<_IOC_SIZESHIFT))
#define _IOC_TYPECHECK(type) sizeof(type)
#define _IO(type,nr)         _IOC(_IOC_NONE,(type),(nr),0)
#define _IOR(type,nr,data)   _IOC(_IOC_READ,(type),(nr),_IOC_TYPECHECK(data))
#define _IOW(type,nr,data)   _IOC(_IOC_WRITE,(type),(nr),_IOC_TYPECHECK(data))
#define _IOWR(type,nr,data)  _IOC(_IOC_READ|_IOC_WRITE,(type),(nr),_IOC_TYPECHECK(data))

#define _IOC_DIR(nr)  (((nr)>>_IOC_DIRSHIFT)&_IOC_DIRMASK)
#define _IOC_TYPE(nr) (((nr)>>_IOC_TYPESHIFT)&_IOC_TYPEMASK)
#define _IOC_NR(nr)   (((nr)>>_IOC_NRSHIFT)&_IOC_NRMASK)
#define _IOC_SIZE(nr) (((nr)>>_IOC_SIZESHIFT)&_IOC_SIZEMASK)

extern int ioctl(int fd,unsigned long action,...);
#endif
