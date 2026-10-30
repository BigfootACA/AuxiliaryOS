/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _LINUX_NSFS_H
#define _LINUX_NSFS_H
#include<sys/ioctl.h>
#include<stdint.h>

#define NSIO 0xb7
#define NS_GET_USERNS          _IO(NSIO,0x1)
#define NS_GET_PARENT          _IO(NSIO,0x2)
#define NS_GET_NSTYPE          _IO(NSIO,0x3)
#define NS_GET_OWNER_UID       _IO(NSIO,0x4)
#define NS_GET_MNTNS_ID        _IOR(NSIO,0x5,uint64_t)
#define NS_GET_PID_FROM_PIDNS  _IOR(NSIO,0x6,int)
#define NS_GET_TGID_FROM_PIDNS _IOR(NSIO,0x7,int)
#define NS_GET_PID_IN_PIDNS    _IOR(NSIO,0x8,int)
#define NS_GET_TGID_IN_PIDNS   _IOR(NSIO,0x9,int)

struct mnt_ns_info{
	uint32_t size;
	uint32_t nr_mounts;
	uint64_t mnt_ns_id;
};

#define NS_MNT_GET_INFO  _IOR(NSIO,0xa,struct mnt_ns_info)
#define NS_MNT_GET_NEXT  _IOR(NSIO,0xb,struct mnt_ns_info)
#define NS_MNT_GET_PREV  _IOR(NSIO,0xc,struct mnt_ns_info)
#define NS_GET_ID        _IOR(NSIO,0xd,uint64_t)
#endif
