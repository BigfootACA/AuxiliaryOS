/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

static void flash_erase_usage(void){
	puts("Usage: flash_erase [options] MTD_DEVICE <start offset> <block count>\n"
	     "Erase blocks of the specified MTD device. A count of 0 erases to the end.\n\n"
	     "  -N, --noskipbad  do not skip bad blocks\n"
	     "  -j, --jffs2      unavailable in this build\n"
	     "  -c, --cleanmarker=SIZE  unavailable in this build\n"
	     "  -u, --unlock     unavailable in this build\n"
	     "  -q, --quiet      do not display progress\n"
	     "      --silent     same as --quiet\n"
	     "      --help       display this help and exit\n"
	     "      --version    output version information and exit");
}

enum{OPTION_SILENT=0x100,OPTION_HELP,OPTION_VERSION};

static const struct option erase_options[]={
	{"jffs2",no_argument,NULL,'j'},
	{"cleanmarker",required_argument,NULL,'c'},
	{"noskipbad",no_argument,NULL,'N'},
	{"unlock",no_argument,NULL,'u'},
	{"quiet",no_argument,NULL,'q'},
	{"silent",no_argument,NULL,OPTION_SILENT},
	{"help",no_argument,NULL,OPTION_HELP},
	{"version",no_argument,NULL,OPTION_VERSION},
	{NULL,0,NULL,0},
};

static int unsupported(const char*option){
	ktool_error("%s is unavailable: this MTD backend has no JFFS2 or lock API",
		option);
	errno=EOPNOTSUPP;
	return 1;
}

int flash_erase_main(int argc,char**argv){
	struct mtd_info_user info;
	uint64_t start,count,blocks,offset;
	char path[64];
	bool quiet=false,noskipbad=false;
	int option,fd,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"jhc:Nuq",erase_options,NULL))>=0)
		switch(option){
		case 'N':noskipbad=true;break;
		case 'q':case OPTION_SILENT:quiet=true;break;
		case 'h':case OPTION_HELP:flash_erase_usage();return 0;
		case 'V':case OPTION_VERSION:puts("flash_erase (ktools) 1.0");return 0;
		case 'j':return unsupported("--jffs2");
		case 'c':return unsupported("--cleanmarker");
		case 'u':return unsupported("--unlock");
		default:flash_erase_usage();return 1;
	}
	if(argc-optind!=3){flash_erase_usage();return 1;}
	if(!ktool_mtd_parse_size(argv[optind+1],&start)||
	   !ktool_mtd_parse_size(argv[optind+2],&count)){
		ktool_error("invalid start offset or block count");
		return 1;
	}
	if((fd=ktool_mtd_open(argv[optind],O_RDWR,path,sizeof(path)))<0){
		ktool_perror(argv[optind]);return 1;
	}
	if(ktool_mtd_get_info(fd,&info)<0){ktool_perror(path);goto out;}
	if(!info.erasesize||start>info.size||start%info.erasesize){
		ktool_error("start offset must align to the erase size");
		goto out;
	}
	blocks=(info.size-start)/info.erasesize;
	if(count&&count<blocks)blocks=count;
	if(count>blocks){ktool_error("erase range exceeds the device");goto out;}
	for(uint64_t block=0;block<blocks;block++){
		int bad;
		int64_t check;
		offset=start+block*info.erasesize;
		check=(int64_t)offset;
		if(!noskipbad&&(bad=ioctl(fd,MEMGETBADBLOCK,&check))!=0){
			if(bad<0){ktool_perror(path);goto out;}
			if(!quiet)printf("Skipping bad block at 0x%llx\n",
				(unsigned long long)offset);
			continue;
		}
		if(ktool_mtd_erase(fd,offset,info.erasesize)<0){
			ktool_error("erase failed at 0x%llx: %s",
				(unsigned long long)offset,strerror(errno));
			goto out;
		}
		if(!quiet)printf("Erasing %u KiB @ 0x%llx -- %llu%% complete\n",
			info.erasesize/1024,(unsigned long long)offset,
			(unsigned long long)((block+1)*100/(blocks?:1)));
	}
	status=0;
	out:
	close(fd);
	return status;
}

int flash_eraseall_main(int argc,char**argv){
	char*forward[8]={(char*)"flash_erase",NULL,NULL,NULL,NULL,NULL,NULL,NULL};
	bool quiet=false,noskipbad=false;
	int option,out=1;
	optind=0;
	while((option=getopt_long(argc,argv,"jhVc:Nuq",erase_options,NULL))>=0)
		switch(option){
		case 'h':case OPTION_HELP:
			puts("Usage: flash_eraseall [-q] MTD_DEVICE\n"
			     "Erase the complete MTD device.");
			return 0;
		case 'V':case OPTION_VERSION:
			puts("flash_eraseall (ktools) 1.0");return 0;
		case 'q':case OPTION_SILENT:quiet=true;break;
		case 'N':noskipbad=true;break;
		case 'j':return unsupported("--jffs2");
		case 'c':return unsupported("--cleanmarker");
		case 'u':return unsupported("--unlock");
		default:return 1;
	}
	if(argc-optind!=1){puts("Usage: flash_eraseall [-q] MTD_DEVICE");return 1;}
	if(quiet)forward[out++]=(char*)"-q";
	if(noskipbad)forward[out++]=(char*)"-N";
	forward[out++]=(char*)"--";
	forward[out++]=argv[optind];
	forward[out++]=(char*)"0";
	forward[out++]=(char*)"0";
	return flash_erase_main(out,forward);
}
