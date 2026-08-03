/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_H
#define KTOOLS_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/stat.h>

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

typedef int(*ktool_fn)(int,char**);
typedef struct ktool_applet{
	const char*name;
	ktool_fn fn;
}ktool_applet;

extern const char*ktool_name;

const char*ktool_basename(const char*path);
void ktool_error(const char*fmt,...);
void ktool_perror(const char*path);
bool ktool_parse_u64(const char*value,uint64_t*out,int base);
int ktool_write_all(int fd,const void*buf,size_t len);

int eeprog_main(int argc,char**argv);
int flash_erase_main(int argc,char**argv);
int flash_eraseall_main(int argc,char**argv);
int flashcp_main(int argc,char**argv);
int gpio_event_mon_main(int argc,char**argv);
int gpio_hammer_main(int argc,char**argv);
int gpio_watch_main(int argc,char**argv);
int gpiodetect_main(int argc,char**argv);
int gpioget_main(int argc,char**argv);
int gpioinfo_main(int argc,char**argv);
int gpiomon_main(int argc,char**argv);
int gpionotify_main(int argc,char**argv);
int gpioset_main(int argc,char**argv);
int hexdump_main(int argc,char**argv);
int i2cdetect_main(int argc,char**argv);
int i2cdump_main(int argc,char**argv);
int i2cget_main(int argc,char**argv);
int i2cset_main(int argc,char**argv);
int i2ctransfer_main(int argc,char**argv);
int lsblk_main(int argc,char**argv);
int lsgpio_main(int argc,char**argv);
int lsmtd_main(int argc,char**argv);
int lspci_main(int argc,char**argv);
int lsscsi_main(int argc,char**argv);
int lsusb_main(int argc,char**argv);
int mmio_main(int argc,char**argv);
int mtd_debug_main(int argc,char**argv);
int mtdinfo_main(int argc,char**argv);
int mtdpart_main(int argc,char**argv);
int pcilmr_main(int argc,char**argv);
int setpci_main(int argc,char**argv);
int usb_devices_main(int argc,char**argv);
int usbhid_dump_main(int argc,char**argv);
int usbreset_main(int argc,char**argv);

#endif
