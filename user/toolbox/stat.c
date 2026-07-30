/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static const char*file_type(mode_t mode){
	if(S_ISREG(mode))return "regular file";
	if(S_ISDIR(mode))return "directory";
	if(S_ISLNK(mode))return "symbolic link";
	if(S_ISCHR(mode))return "character special file";
	if(S_ISBLK(mode))return "block special file";
	if(S_ISFIFO(mode))return "fifo";
	return "unknown";
}

static void mode_text(mode_t mode,char out[11]){
	static const char bits[]="rwxrwxrwx";
	int i;
	out[0]=S_ISDIR(mode)?'d':S_ISLNK(mode)?'l':S_ISCHR(mode)?'c':
		S_ISBLK(mode)?'b':S_ISFIFO(mode)?'p':'-';
	for(i=0;i<9;i++)out[i+1]=(mode&(0400>>i))?bits[i]:'-';
	out[10]=0;
}

static void stat_format(const char*fmt,const char*path,const struct stat*st){
	char mode[11],target[2048];
	const char*p=fmt;
	ssize_t n;
	mode_text(st->st_mode,mode);
	while(*p){
		if(*p!='%'||p[1]=='%'){
			putchar(*p);
			if(*p=='%')p++;
			p++;
			continue;
		}
		p++;
		switch(*p++){
			case 'a':printf("%o",st->st_mode&07777);break;
			case 'A':put(mode);break;
			case 'b':printf("%lld",st->st_blocks);break;
			case 'B':printf("512");break;
			case 'd':printf("%llu",st->st_dev);break;
			case 'D':printf("%llx",st->st_dev);break;
			case 'f':printf("%x",st->st_mode);break;
			case 'F':put(file_type(st->st_mode));break;
			case 'g':printf("%u",st->st_gid);break;
			case 'G':put("root");break;
			case 'h':printf("%u",st->st_nlink);break;
			case 'i':printf("%llu",st->st_ino);break;
			case 'n':put(path);break;
			case 'N':
				printf("'%s'",path);
				n=readlink(path,target,sizeof(target)-1);
				if(n>=0){target[n]=0;printf(" -> '%s'",target);}
				break;
			case 's':printf("%lld",st->st_size);break;
			case 't':printf("%x",major(st->st_rdev));break;
			case 'T':printf("%x",minor(st->st_rdev));break;
			case 'u':printf("%u",st->st_uid);break;
			case 'U':put("root");break;
			default:put("?");break;
		}
	}
}

int stat_main(int argc,char**argv){
	bool follow=false;
	const char*format=NULL;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"-L")){follow=true;i++;continue;}
		if(!strcmp(argv[i],"-c")&&i+1<argc){format=argv[i+1];i+=2;continue;}
		error_msg("invalid option -- '%s'",argv[i]);
		return 1;
	}
	if(i==argc){error_msg("missing operand");return 1;}
	for(;i<argc;i++){
		struct stat st;
		char mode[11];
		if((follow?stat(argv[i],&st):lstat(argv[i],&st))<0){
			perror_msg(argv[i]);status=1;continue;
		}
		if(format){stat_format(format,argv[i],&st);put("\n");continue;}
		mode_text(st.st_mode,mode);
		printf("  File: ");stat_format("%N",argv[i],&st);put("\n");
		printf("  Size: %-10lld Blocks: %-10lld IO Block: %-6d %s\n",
			st.st_size,st.st_blocks,st.st_blksize,file_type(st.st_mode));
		printf("Device: %u,%u Inode: %-10llu Links: %u\n",
			major(st.st_dev),minor(st.st_dev),st.st_ino,st.st_nlink);
		printf("Access: (%04o/%s)  Uid: (%5u/root)   Gid: (%5u/root)\n",
			st.st_mode&07777,mode,st.st_uid,st.st_gid);
		puts("Access: 1970-01-01 00:00:00.000000000 +0000");
		puts("Modify: 1970-01-01 00:00:00.000000000 +0000");
		puts("Change: 1970-01-01 00:00:00.000000000 +0000");
	}
	return status;
}
