/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"
#include<linux/blkpg.h>

static void mtdpart_usage(void){
	puts("Usage: mtdpart add [OPTION] <MTD_DEVICE> <PART_NAME> <START> <SIZE>\n"
	     "       mtdpart del [OPTION] <MTD_DEVICE> <PART_NUMBER>\n"
	     "  -h, --help     display this help\n"
	     "  -V, --version  display version information\n"
	     "Add or remove a Linux MTD partition. SIZE 0 uses the remaining space.");
}

static const struct option long_options[]={
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

int mtdpart_main(int argc,char**argv){
	struct blkpg_ioctl_arg argument;
	struct blkpg_partition partition;
	struct mtd_info_user info;
	uint64_t start,size,number;
	char path[64];
	int option,fd,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"hV",long_options,NULL))>=0)
		switch(option){
		case 'h':mtdpart_usage();return 0;
		case 'V':puts("mtdpart (ktools) 1.0");return 0;
		default:mtdpart_usage();return 1;
	}
	if(argc-optind<2){mtdpart_usage();return 1;}
	memzero(&argument,sizeof(argument)),memzero(&partition,sizeof(partition));
	if(!strcmp(argv[optind],"add")){
		if(argc-optind!=5||!argv[optind+2][0]||
		   strlen(argv[optind+2])>=sizeof(partition.devname)||
		   !ktool_mtd_parse_size(argv[optind+3],&start)||
		   !ktool_mtd_parse_size(argv[optind+4],&size)){
			mtdpart_usage();return 1;
		}
		argument.op=BLKPG_ADD_PARTITION;
		partition.start=(long long)start,partition.length=(long long)size;
		strlcpy(partition.devname,argv[optind+2],sizeof(partition.devname));
	}else if(!strcmp(argv[optind],"del")){
		if(argc-optind!=3||!ktool_parse_u64(argv[optind+2],&number,10)||number>INT_MAX){
			mtdpart_usage();return 1;
		}
		argument.op=BLKPG_DEL_PARTITION,partition.pno=(int)number;
	}else{mtdpart_usage();return 1;}
	if((fd=ktool_mtd_open(argv[optind+1],O_RDWR,path,sizeof(path)))<0){
		ktool_perror(argv[optind+1]);return 1;
	}
	if(argument.op==BLKPG_ADD_PARTITION){
		if(ktool_mtd_get_info(fd,&info)<0){ktool_perror(path);goto out;}
		if(start>info.size){ktool_error("partition start exceeds the device");goto out;}
		if(!size)size=info.size-start,partition.length=(long long)size;
		if(start>INT64_MAX||size>INT64_MAX||size>info.size-start){
			ktool_error("partition range exceeds the device");goto out;
		}
	}
	argument.datalen=sizeof(partition),argument.data=&partition;
	if(ioctl(fd,BLKPG,&argument)<0){ktool_perror(path);goto out;}
	status=0;
	out:close(fd);return status;
}
