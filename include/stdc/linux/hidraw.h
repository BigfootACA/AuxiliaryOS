/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_HIDRAW_H
#define _UAPI_LINUX_HIDRAW_H

#include<linux/types.h>
#include<sys/ioctl.h>

#define HID_MAX_DESCRIPTOR_SIZE 4096U

struct hidraw_report_descriptor{
	__u32 size;
	__u8 value[HID_MAX_DESCRIPTOR_SIZE];
};

struct hidraw_devinfo{
	__u32 bustype;
	__s16 vendor;
	__s16 product;
};

#define HIDIOCGRDESCSIZE _IOR('H',0x01,int)
#define HIDIOCGRDESC     _IOR('H',0x02,struct hidraw_report_descriptor)
#define HIDIOCGRAWINFO   _IOR('H',0x03,struct hidraw_devinfo)
#define HIDIOCGRAWNAME(_len) _IOC(_IOC_READ,'H',0x04,(_len))
#define HIDIOCGRAWPHYS(_len) _IOC(_IOC_READ,'H',0x05,(_len))
#define HIDIOCSFEATURE(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x06,(_len))
#define HIDIOCGFEATURE(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x07,(_len))
#define HIDIOCGRAWUNIQ(_len) _IOC(_IOC_READ,'H',0x08,(_len))
#define HIDIOCSINPUT(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x09,(_len))
#define HIDIOCGINPUT(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x0a,(_len))
#define HIDIOCSOUTPUT(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x0b,(_len))
#define HIDIOCGOUTPUT(_len) _IOC(_IOC_READ|_IOC_WRITE,'H',0x0c,(_len))
#define HIDIOCREVOKE _IOW('H',0x0d,int)
#define HIDIOCTL_LAST 0x0dU

#endif
