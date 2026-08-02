/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

static void mtd_debug_usage(void){
	puts("Usage: mtd_debug info <device>\n"
	     "       mtd_debug read <device> <offset> <len> <dest-filename>\n"
	     "       mtd_debug write <device> <offset> <len> <source-filename>\n"
	     "       mtd_debug erase <device> <offset> <len>\n"
	     "       mtd_debug [--help | --version]");
}

static const struct option long_options[]={
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static int debug_transfer(
	int mtd,const char*filename,uint64_t offset,uint64_t length,bool write_mtd
){
	char buffer[2048];
	int other;
	if(write_mtd){
		void*image;
		int saved;
		if(length>SIZE_MAX){errno=EOVERFLOW;return -1;}
		if((other=open(filename,O_RDONLY))<0)return -1;
		if(!(image=malloc((size_t)length?:1))){close(other);return -1;}
		if(ktool_mtd_read_full(other,image,(size_t)length)<0){
			saved=errno,free(image),close(other),errno=saved;
			return -1;
		}
		close(other);
		if(ktool_mtd_seek(mtd,offset)<0||
		   ktool_write_all(mtd,image,(size_t)length)<0){
			saved=errno,free(image),errno=saved;
			return -1;
		}
		free(image);
		return 0;
	}
	other=open(filename,O_WRONLY|O_CREAT|O_TRUNC,0666);
	if(other<0)return -1;
	if(ktool_mtd_seek(mtd,offset)<0)goto fail;
	while(length){
		size_t chunk=(size_t)MIN(length,(uint64_t)sizeof(buffer));
		if(ktool_mtd_read_full(mtd,buffer,chunk)<0||
		   ktool_write_all(other,buffer,chunk)<0)goto fail;
		length-=chunk;
	}
	close(other);
	return 0;
	fail:
	close(other);
	return -1;
}

static void print_info(const struct mtd_info_user*info){
	printf("mtd.type = 0x%x (%s)\n",info->type,ktool_mtd_type_name(info->type));
	printf("mtd.flags = 0x%x\n",info->flags);
	printf("mtd.size = 0x%x (%u)\n",info->size,info->size);
	printf("mtd.erasesize = 0x%x (%u)\n",info->erasesize,info->erasesize);
	printf("mtd.writesize = 0x%x (%u)\n",info->writesize,info->writesize);
	printf("mtd.oobsize = 0x%x (%u)\n",info->oobsize,info->oobsize);
}

int mtd_debug_main(int argc,char**argv){
	struct mtd_info_user info;
	const char*command;
	uint64_t offset=0,length=0;
	char path[64];
	bool writing;
	int option,fd,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"hV",long_options,NULL))>=0)
		switch(option){
		case 'h':mtd_debug_usage();return 0;
		case 'V':puts("mtd_debug (ktools) 1.0");return 0;
		default:mtd_debug_usage();return 1;
	}
	if(argc-optind<2){mtd_debug_usage();return 1;}
	command=argv[optind];
	if(!strcmp(command,"info")){
		if(argc-optind!=2){mtd_debug_usage();return 1;}
		writing=false;
	}else if(!strcmp(command,"read")||!strcmp(command,"write")){
		if(argc-optind!=5){mtd_debug_usage();return 1;}
		if(!ktool_mtd_parse_size(argv[optind+2],&offset)||
		   !ktool_mtd_parse_size(argv[optind+3],&length)){
			ktool_error("invalid offset or length");return 1;
		}
		writing=!strcmp(command,"write");
	}else if(!strcmp(command,"erase")){
		if(argc-optind!=4){mtd_debug_usage();return 1;}
		if(!ktool_mtd_parse_size(argv[optind+2],&offset)||
		   !ktool_mtd_parse_size(argv[optind+3],&length)){
			ktool_error("invalid offset or length");return 1;
		}
		writing=true;
	}else{ktool_error("unknown operation '%s'",command);return 1;}
	if((fd=ktool_mtd_open(argv[optind+1],writing?O_RDWR:O_RDONLY,path,sizeof(path)))<0){
		ktool_perror(argv[optind+1]);return 1;
	}
	if(ktool_mtd_get_info(fd,&info)<0){ktool_perror(path);goto out;}
	if(offset>info.size||length>info.size-offset){
		ktool_error("requested range exceeds the device");goto out;
	}
	if(!strcmp(command,"info"))print_info(&info);
	else if(!strcmp(command,"erase")){
		if(ktool_mtd_erase(fd,offset,length)<0){ktool_perror(path);goto out;}
	}else if(debug_transfer(fd,argv[optind+4],offset,length,writing)<0){
		ktool_perror(writing?argv[optind+4]:path);goto out;
	}
	status=0;
	out:
	close(fd);
	return status;
}
