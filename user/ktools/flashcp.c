/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

static void flashcp_usage(void){
	puts("Usage: flashcp [-v | --verbose] [-A | --erase-all] FILE MTD_DEVICE\n"
	     "       flashcp [-p | --partition] FILE MTD_DEVICE\n"
	     "       flashcp [-l | --wr-last=BYTES] FILE MTD_DEVICE\n\n"
	     "  -v, --verbose        show progress\n"
	     "  -p, --partition      copy only changed erase blocks\n"
	     "  -A, --erase-all      erase the complete device\n"
	     "  -l, --wr-last=BYTES  write the first BYTES last\n"
	     "  -h, --help           show this help\n"
	     "  -V, --version        show version information");
}

static int erase_range(int fd,uint64_t bytes,uint32_t erasesize,bool verbose){
	uint64_t blocks=bytes/erasesize;
	for(uint64_t block=0;block<blocks;block++){
		uint64_t offset=block*erasesize;
		if(ktool_mtd_erase(fd,offset,erasesize)<0)return -1;
		if(verbose)printf("Erased %llu/%llu blocks\n",
			(unsigned long long)(block+1),(unsigned long long)blocks);
	}
	return 0;
}

static int copy_range(int source,int device,uint64_t offset,uint64_t length){
	char buffer[2048];
	if(ktool_mtd_seek(source,offset)<0||ktool_mtd_seek(device,offset)<0)return -1;
	while(length){
		size_t chunk=(size_t)MIN(length,(uint64_t)sizeof(buffer));
		if(ktool_mtd_read_full(source,buffer,chunk)<0||
		   ktool_write_all(device,buffer,chunk)<0)return -1;
		length-=chunk;
	}
	return 0;
}

static int verify_range(int source,int device,uint64_t length){
	uint8_t expected[1024],actual[1024];
	uint64_t offset=0;
	while(offset<length){
		size_t chunk=(size_t)MIN(length-offset,(uint64_t)sizeof(expected));
		if(ktool_mtd_seek(source,offset)<0||
		   ktool_mtd_read_full(source,expected,chunk)<0||
		   ktool_mtd_seek(device,offset)<0||
		   ktool_mtd_read_full(device,actual,chunk)<0)return -1;
		if(memcmp(expected,actual,chunk)){errno=EIO;return -1;}
		offset+=chunk;
	}
	return 0;
}

static int copy_changed(
	int source,int device,uint64_t length,uint32_t erasesize,bool verbose
){
	uint8_t*expected=malloc(erasesize),*actual=malloc(erasesize);
	uint64_t offset=0;
	int status=-1;
	if(!expected||!actual){errno=ENOMEM;goto out;}
	while(offset<length){
		size_t chunk=(size_t)MIN(length-offset,(uint64_t)erasesize);
		if(ktool_mtd_seek(source,offset)<0||
		   ktool_mtd_read_full(source,expected,chunk)<0||
		   ktool_mtd_seek(device,offset)<0||
		   ktool_mtd_read_full(device,actual,chunk)<0)goto out;
		if(memcmp(expected,actual,chunk)){
			if(ktool_mtd_erase(device,offset,erasesize)<0||
			   ktool_mtd_seek(device,offset)<0||
			   ktool_write_all(device,expected,chunk)<0)goto out;
			if(verbose)printf("Updated erase block at 0x%llx\n",
				(unsigned long long)offset);
		}else if(verbose)printf("Skipped erase block at 0x%llx\n",
			(unsigned long long)offset);
		offset+=erasesize;
	}
	status=0;
	out:
	free(expected),free(actual);
	return status;
}

int flashcp_main(int argc,char**argv){
	struct mtd_info_user info;
	struct stat source_stat;
	uint64_t image_size,erase_bytes,write_last=0;
	bool verbose=false,erase_all=false,partition=false;
	char path[64];
	int arg=1,source=-1,device=-1,status=1;
	while(arg<argc&&argv[arg][0]=='-'){
		const char*option=argv[arg++];
		if(!strcmp(option,"--"))break;
		if(!strcmp(option,"-h")||!strcmp(option,"--help")){
			flashcp_usage();return 0;
		}
		if(!strcmp(option,"-V")||!strcmp(option,"--version")){
			puts("flashcp (ktools) 1.0");return 0;
		}
		if(!strcmp(option,"-v")||!strcmp(option,"--verbose"))verbose=true;
		else if(!strcmp(option,"-A")||!strcmp(option,"--erase-all"))erase_all=true;
		else if(!strcmp(option,"-p")||!strcmp(option,"--partition"))partition=true;
		else if(!strcmp(option,"-l")){
			if(arg>=argc||!ktool_mtd_parse_size(argv[arg++],&write_last)){
				ktool_error("invalid --wr-last value");return 1;
			}
		}else if(!strncmp(option,"--wr-last=",10)){
			if(!ktool_mtd_parse_size(option+10,&write_last)){
				ktool_error("invalid --wr-last value");return 1;
			}
		}else{ktool_error("unrecognized option '%s'",option);return 1;}
	}
	if(argc-arg!=2){flashcp_usage();return 1;}
	if(partition&&(erase_all||write_last)){
		ktool_error("--partition cannot be combined with --erase-all or --wr-last");
		return 1;
	}
	if((source=open(argv[arg],O_RDONLY))<0){ktool_perror(argv[arg]);goto out;}
	if(fstat(source,&source_stat)<0||source_stat.st_size<0){
		ktool_perror(argv[arg]);goto out;
	}
	image_size=(uint64_t)source_stat.st_size;
	if((device=ktool_mtd_open(argv[arg+1],O_RDWR,path,sizeof(path)))<0){
		ktool_perror(argv[arg+1]);goto out;
	}
	if(ktool_mtd_get_info(device,&info)<0){ktool_perror(path);goto out;}
	if(!info.erasesize||image_size>info.size||write_last>image_size){
		ktool_error("image or erase geometry does not fit the device");goto out;
	}
	if(partition){
		if(copy_changed(source,device,image_size,info.erasesize,verbose)<0){
			ktool_perror(path);goto out;
		}
	}else{
		erase_bytes=erase_all?info.size:
			(image_size?((image_size-1)/info.erasesize+1)*info.erasesize:0);
		if(erase_range(device,erase_bytes,info.erasesize,verbose)<0){
			ktool_perror(path);goto out;
		}
		if(copy_range(source,device,write_last,image_size-write_last)<0||
		   (write_last&&copy_range(source,device,0,write_last)<0)){
			ktool_perror(path);goto out;
		}
	}
	if(verify_range(source,device,image_size)<0){
		ktool_error("verification failed: %s",strerror(errno));goto out;
	}
	if(verbose)puts("Verification complete");
	status=0;
	out:
	if(device>=0)close(device);
	if(source>=0)close(source);
	return status;
}
