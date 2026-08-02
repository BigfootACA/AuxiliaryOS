/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

static void mtdinfo_usage(void){
	puts("Usage: mtdinfo <mtd device> [--map | -M]\n"
	     "       mtdinfo --all\n"
	     "       mtdinfo [--help | --version]\n\n"
	     "  -M, --map      print eraseblock map\n"
	     "  -u, --ubi-info unavailable in this build\n"
	     "  -a, --all      print all MTD devices\n"
	     "  -h, --help     print help\n"
	     "  -V, --version  print version");
}

static const struct option long_options[]={
	{"ubi-info",no_argument,NULL,'u'},
	{"map",no_argument,NULL,'M'},
	{"all",no_argument,NULL,'a'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static void print_geometry(
	const char*path,unsigned index,const struct mtd_info_user*info,bool compact
){
	int regions=0;
	char size[32],erase[32],write[32];
	int fd=open(path,O_RDONLY);
	if(fd>=0){(void)ioctl(fd,MEMGETREGIONCOUNT,&regions);close(fd);}
	if(compact){
		printf("mtd%u: %s, %s, erase %s, write %s%s\n",index,
			ktool_mtd_type_name(info->type),
			ktool_mtd_format_size(size,sizeof(size),info->size,false,false),
			ktool_mtd_format_size(erase,sizeof(erase),info->erasesize,false,false),
			ktool_mtd_format_size(write,sizeof(write),info->writesize,false,false),
			(info->flags&MTD_WRITEABLE)?"":" [read only]");
		return;
	}
	printf("MTD device:                     %s\n",path);
	printf("MTD index:                      %u\n",index);
	printf("Type:                           %s\n",ktool_mtd_type_name(info->type));
	printf("Flags:                          0x%x\n",info->flags);
	printf("Size:                           %u bytes\n",info->size);
	printf("Eraseblock size:                %u bytes\n",info->erasesize);
	printf("Minimum input/output unit size: %u bytes\n",info->writesize);
	printf("OOB size:                       %u bytes\n",info->oobsize);
	printf("Additional erase regions:       %d\n",regions);
}

static int print_map(const struct mtd_info_user*info){
	uint64_t blocks;
	if(mtd_type_is_nand_user(info)){
		ktool_error("bad-block map is unavailable for NAND devices");
		errno=EOPNOTSUPP;
		return -1;
	}
	if(!info->erasesize){errno=EOPNOTSUPP;return -1;}
	blocks=info->size/info->erasesize;
	puts("Eraseblock map:");
	for(uint64_t block=0;block<blocks;block++)
		printf("  %llu: 0x%08llx-0x%08llx\n",
			(unsigned long long)block,
			(unsigned long long)(block*info->erasesize),
			(unsigned long long)((block+1)*info->erasesize-1));
	return 0;
}

int mtdinfo_main(int argc,char**argv){
	ktool_mtd_device*devices=NULL;
	struct mtd_info_user info;
	bool all=false,map=false;
	const char*device=NULL;
	char path[64];
	struct stat st;
	unsigned index=0;
	size_t count=0;
	int option,fd=-1,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"uMahV",long_options,NULL))>=0)
		switch(option){
		case 'a':all=true;break;
		case 'M':map=true;break;
		case 'u':ktool_error("UBI layout information is unavailable");return 1;
		case 'h':mtdinfo_usage();return 0;
		case 'V':puts("mtdinfo (ktools) 1.0");return 0;
		default:mtdinfo_usage();return 1;
	}
	if(argc-optind>1){ktool_error("more than one MTD device specified");return 1;}
	if(argc-optind==1)device=argv[optind];
	if(all){
		if(device||map){ktool_error("--all cannot be combined with a device or --map");return 1;}
		if(ktool_mtd_scan(&devices,&count)<0){ktool_perror("/dev");return 1;}
		printf("Count of MTD devices:           %zu\n",count);
		if(count){
			printf("Present MTD devices:           ");
			for(size_t i=0;i<count;i++)printf("%smtd%u",i?", ":"",devices[i].index);
			putchar('\n');
		}
		for(size_t i=0;i<count;i++)print_geometry(devices[i].path,
			devices[i].index,&devices[i].info,true);
		ktool_mtd_scan_free(devices);
		return 0;
	}
	if(!device){mtdinfo_usage();return 1;}
	if((fd=ktool_mtd_open(device,O_RDONLY,path,sizeof(path)))<0){
		ktool_perror(device);return 1;
	}
	if(ktool_mtd_get_info(fd,&info)<0||fstat(fd,&st)<0){ktool_perror(path);goto out;}
	if(S_ISCHR(st.st_mode)&&major(st.st_rdev)==KTOOL_MTD_MAJOR)
		index=minor(st.st_rdev)/2;
	print_geometry(path,index,&info,false);
	if(map&&print_map(&info)<0){ktool_perror(path);goto out;}
	status=0;
	out:
	close(fd);
	return status;
}
