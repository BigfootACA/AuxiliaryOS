/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"
#include<linux/blkpg.h>

static void mtdpart_usage(void){
	puts("Usage: mtdpart add <MTD_DEVICE> <PART_NAME> <START> <SIZE>\n"
	     "       mtdpart del <MTD_DEVICE> <PART_NUMBER>\n"
	     "Add or remove a Linux MTD partition. SIZE 0 uses the remaining space.");
}

int mtdpart_main(int argc,char**argv){
	struct blkpg_ioctl_arg argument;
	struct blkpg_partition partition;
	struct mtd_info_user info;
	uint64_t start,size,number;
	char path[64];
	int fd,status=1;
	if(argc==2&&(!strcmp(argv[1],"-h")||!strcmp(argv[1],"--help"))){
		mtdpart_usage();return 0;
	}
	if(argc==2&&(!strcmp(argv[1],"-V")||!strcmp(argv[1],"--version"))){
		puts("mtdpart (ktools) 1.0");return 0;
	}
	if(argc<3){mtdpart_usage();return 1;}
	memzero(&argument,sizeof(argument)),memzero(&partition,sizeof(partition));
	if(!strcmp(argv[1],"add")){
		if(argc!=6||!argv[3][0]||strlen(argv[3])>=sizeof(partition.devname)||
		   !ktool_mtd_parse_size(argv[4],&start)||
		   !ktool_mtd_parse_size(argv[5],&size)){
			mtdpart_usage();return 1;
		}
		argument.op=BLKPG_ADD_PARTITION;
		partition.start=(long long)start,partition.length=(long long)size;
		strlcpy(partition.devname,argv[3],sizeof(partition.devname));
	}else if(!strcmp(argv[1],"del")){
		if(argc!=4||!ktool_parse_u64(argv[3],&number,10)||number>INT_MAX){
			mtdpart_usage();return 1;
		}
		argument.op=BLKPG_DEL_PARTITION,partition.pno=(int)number;
	}else{mtdpart_usage();return 1;}
	if((fd=ktool_mtd_open(argv[2],O_RDWR,path,sizeof(path)))<0){
		ktool_perror(argv[2]);return 1;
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
