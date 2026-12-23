/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device administration applets in one static executable.
 */

#include"ktools.h"

const char*ktool_name="ktools";

static const ktool_applet applets[]={
#ifdef CONFIG_MODULES
	{"insmod",modules_main},
	{"lsmod",modules_main},
	{"modprobe",modules_main},
	{"rmmod",modules_main},
#endif
	{"battstats",battstats_main},
	{"blkid",blkid_main},
	{"busctl",busctl_main},
	{"brightnessctl",brightnessctl_main},
	{"clk",clk_main},
	{"cpupower",cpupower_main},
	{"devfreq",devfreq_main},
	{"devctl",devctl_main},
	{"eeprog",eeprog_main},
	{"flash_erase",flash_erase_main},
	{"flash_eraseall",flash_eraseall_main},
	{"flashcp",flashcp_main},
	{"fusermount3",fusermount3_main},
	{"gpio-event-mon",gpio_event_mon_main},
	{"gpio-hammer",gpio_hammer_main},
	{"gpio-watch",gpio_watch_main},
	{"gpiodetect",gpiodetect_main},
	{"gpioget",gpioget_main},
	{"gpioinfo",gpioinfo_main},
	{"gpiomon",gpiomon_main},
	{"gpionotify",gpionotify_main},
	{"gpioset",gpioset_main},
	{"hexdump",hexdump_main},
	{"i2cdetect",i2cdetect_main},
	{"i2cdump",i2cdump_main},
	{"i2cget",i2cget_main},
	{"i2cset",i2cset_main},
	{"i2ctransfer",i2ctransfer_main},
	{"kexec",kexec_main},
	{"losetup",losetup_main},
	{"lsblk",lsblk_main},
	{"mkfs.fat",mkfs_fat_main},
	{"mkfs.ext4",mkfs_ext4_main},
	{"mkfs.exfat",mkfs_exfat_main},
	{"mkfs.f2fs",mkfs_f2fs_main},
	{"resize.ext4",resize_ext4_main},
	{"lsgpio",lsgpio_main},
	{"lsmtd",lsmtd_main},
	{"lspci",lspci_main},
	{"lsscsi",lsscsi_main},
	{"lsusb",lsusb_main},
	{"mmio",mmio_main},
	{"mtd_debug",mtd_debug_main},
	{"mtdinfo",mtdinfo_main},
	{"mtdpart",mtdpart_main},
	{"pcilmr",pcilmr_main},
	{"perf",perf_main},
	{"regulator",regulator_main},
	{"sensors",sensors_main},
	{"setpci",setpci_main},
	{"smbiosctl",smbiosctl_main},
	{"thermal",thermal_main},
	{"trace",trace_main},
	{"upower",upower_main},
	{"usb-devices",usb_devices_main},
	{"usb-tree",lsusb_main},
	{"usbctl",usbctl_main},
	{"usbhid-dump",usbhid_dump_main},
	{"usbreset",usbreset_main},
	{"blkdiscard",storage_main},
	{"blkprotect",storage_main},
	{"blksecure-erase",storage_main},
	{"blkverify",storage_main},
	{"storage",storage_main},
	{"storagectl",storage_main},
	{"write-image",write_image_main},
	{NULL,NULL},
};

static void list_applets(void){
	size_t i;
	for(i=0;applets[i].name;i++)
		printf("%s%s",applets[i].name,applets[i+1].name?" ":"\n");
	if(!i)putchar('\n');
}

static const ktool_applet*find_applet(const char*name){
	for(size_t i=0;applets[i].name;i++)
		if(!strcmp(name,applets[i].name))return &applets[i];
	return NULL;
}

static void usage(void){
	puts("Usage: ktools APPLET [ARGUMENT...]\n"
	     "       ktools --help [APPLET]\n"
	     "       ktools --list\n\n"
	     "  -h, --help [APPLET]  display general or applet help\n"
	     "      --list           list available applets\n\n"
	     "Available applets:");
	list_applets();
}

static int dispatch(const char*name,int argc,char**argv){
	const ktool_applet*applet=find_applet(name);
	if(!applet){ktool_error("unknown applet '%s'",name);return 127;}
	ktool_name=applet->name;
	return applet->fn(argc,argv);
}

int main(int argc,char**argv){
	const char*name=ktool_basename(argv[0]);
	if(!strcmp(name,"ktools")){
		if(argc==2&&!strcmp(argv[1],"--list")){list_applets();return 0;}
		if(argc==2&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))){
			usage();return 0;
		}
		if(argc==3&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))){
			char*help_argv[]={(char*)argv[2],(char*)"--help",NULL};
			return dispatch(argv[2],2,help_argv);
		}
		if(argc<2){usage();return 1;}
		name=argv[1],argv++,argc--;
	}
	return dispatch(name,argc,argv);
}
