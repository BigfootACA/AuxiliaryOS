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

#define KTOOL_PATH_MAX 512

typedef int(*ktool_fn)(int,char**);
typedef struct ktool_applet{
	const char*name;
	ktool_fn fn;
}ktool_applet;

extern const char*ktool_name;

extern const char*ktool_basename(const char*path);
extern void ktool_error(const char*fmt,...);
extern void ktool_perror(const char*path);
extern bool ktool_parse_u64(const char*value,uint64_t*out,int base);
extern int ktool_write_all(int fd,const void*buf,size_t len);

extern int eeprog_main(int argc,char**argv);
extern int flash_erase_main(int argc,char**argv);
extern int flash_eraseall_main(int argc,char**argv);
extern int flashcp_main(int argc,char**argv);
extern int gpio_event_mon_main(int argc,char**argv);
extern int gpio_hammer_main(int argc,char**argv);
extern int gpio_watch_main(int argc,char**argv);
extern int gpiodetect_main(int argc,char**argv);
extern int gpioget_main(int argc,char**argv);
extern int gpioinfo_main(int argc,char**argv);
extern int gpiomon_main(int argc,char**argv);
extern int gpionotify_main(int argc,char**argv);
extern int gpioset_main(int argc,char**argv);
extern int hexdump_main(int argc,char**argv);
extern int i2cdetect_main(int argc,char**argv);
extern int i2cdump_main(int argc,char**argv);
extern int i2cget_main(int argc,char**argv);
extern int i2cset_main(int argc,char**argv);
extern int i2ctransfer_main(int argc,char**argv);
extern int kexec_main(int argc,char**argv);
extern int losetup_main(int argc,char**argv);
extern int lsblk_main(int argc,char**argv);
extern int lsgpio_main(int argc,char**argv);
extern int lsmtd_main(int argc,char**argv);
extern int lspci_main(int argc,char**argv);
extern int lsscsi_main(int argc,char**argv);
extern int lsusb_main(int argc,char**argv);
extern int mkfs_fat_main(int argc,char**argv);
extern int mmio_main(int argc,char**argv);
extern int mtd_debug_main(int argc,char**argv);
extern int mtdinfo_main(int argc,char**argv);
extern int mtdpart_main(int argc,char**argv);
extern int pcilmr_main(int argc,char**argv);
extern int setpci_main(int argc,char**argv);
extern int sensors_main(int argc,char**argv);
extern int thermal_main(int argc,char**argv);
extern int upower_main(int argc,char**argv);
extern int battstats_main(int argc,char**argv);
extern int brightnessctl_main(int argc,char**argv);
extern int cpupower_main(int argc,char**argv);
extern int devfreq_main(int argc,char**argv);
extern int blkid_main(int argc,char**argv);
extern int mkfs_ext4_main(int argc,char**argv);
extern int mkfs_exfat_main(int argc,char**argv);
extern int mkfs_f2fs_main(int argc,char**argv);
extern int resize_ext4_main(int argc,char**argv);
extern int clk_main(int argc,char**argv);
extern int regulator_main(int argc,char**argv);
extern int usb_devices_main(int argc,char**argv);
extern int usbhid_dump_main(int argc,char**argv);
extern int usbreset_main(int argc,char**argv);
extern int modules_main(int argc,char**argv);
extern int busctl_main(int argc,char**argv);
extern int devctl_main(int argc,char**argv);
extern int perf_main(int argc,char**argv);
extern int trace_main(int argc,char**argv);
extern int smbiosctl_main(int argc,char**argv);
extern int fusermount3_main(int argc,char**argv);
extern int usbctl_main(int argc,char**argv);
extern int write_image_main(int argc,char**argv);
extern int storage_main(int argc,char**argv);

#endif
