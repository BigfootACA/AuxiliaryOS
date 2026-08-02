/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

static void flash_erase_usage(void){
	puts("Usage: flash_erase [options] MTD_DEVICE <start offset> <block count>\n"
	     "Erase blocks of the specified MTD device. A count of 0 erases to the end.\n\n"
	     "  -N, --noskipbad  do not skip bad blocks\n"
	     "  -q, --quiet      do not display progress\n"
	     "      --silent     same as --quiet\n"
	     "      --help       display this help and exit\n"
	     "      --version    output version information and exit");
}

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
	int arg=1,fd,status=1;
	while(arg<argc&&argv[arg][0]=='-'){
		const char*option=argv[arg++];
		if(!strcmp(option,"--"))break;
		if(!strcmp(option,"--help")){flash_erase_usage();return 0;}
		if(!strcmp(option,"--version")){puts("flash_erase (ktools) 1.0");return 0;}
		if(!strcmp(option,"-q")||!strcmp(option,"--quiet")||
		   !strcmp(option,"--silent")){quiet=true;continue;}
		if(!strcmp(option,"-N")||!strcmp(option,"--noskipbad")){
			noskipbad=true;continue;
		}
		if(!strcmp(option,"-j")||!strcmp(option,"--jffs2")||
		   !strcmp(option,"-u")||!strcmp(option,"--unlock")||
		   !strcmp(option,"-c")){
			if(!strcmp(option,"-c")&&arg<argc)arg++;
			return unsupported(option);
		}
		if(!strncmp(option,"--cleanmarker=",14))return unsupported(option);
		ktool_error("unrecognized option '%s'",option);
		return 1;
	}
	if(argc-arg!=3){flash_erase_usage();return 1;}
	if(!ktool_mtd_parse_size(argv[arg+1],&start)||
	   !ktool_mtd_parse_size(argv[arg+2],&count)){
		ktool_error("invalid start offset or block count");
		return 1;
	}
	if((fd=ktool_mtd_open(argv[arg],O_RDWR,path,sizeof(path)))<0){
		ktool_perror(argv[arg]);return 1;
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
	char*forward[6]={(char*)"flash_erase",NULL,NULL,NULL,NULL,NULL};
	bool quiet=false,noskipbad=false;
	int out=1,arg=1;
	while(arg<argc&&argv[arg][0]=='-'){
		if(!strcmp(argv[arg],"--help")||!strcmp(argv[arg],"-h")){
			puts("Usage: flash_eraseall [-q] MTD_DEVICE\n"
			     "Erase the complete MTD device.");
			return 0;
		}
		if(!strcmp(argv[arg],"--version")||!strcmp(argv[arg],"-V")){
			puts("flash_eraseall (ktools) 1.0");return 0;
		}
		if(!strcmp(argv[arg],"-q")||!strcmp(argv[arg],"--quiet")||
		   !strcmp(argv[arg],"--silent"))quiet=true,arg++;
		else if(!strcmp(argv[arg],"-N")||!strcmp(argv[arg],"--noskipbad"))
			noskipbad=true,arg++;
		else return unsupported(argv[arg]);
	}
	if(argc-arg!=1){puts("Usage: flash_eraseall [-q] MTD_DEVICE");return 1;}
	if(quiet)forward[out++]=(char*)"-q";
	if(noskipbad)forward[out++]=(char*)"-N";
	forward[out++]=argv[arg];
	forward[out++]=(char*)"0";
	forward[out++]=(char*)"0";
	return flash_erase_main(out,forward);
}
