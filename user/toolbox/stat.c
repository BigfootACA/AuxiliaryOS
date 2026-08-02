/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static const char*file_type(mode_t mode){
	if(S_ISREG(mode))return "regular file";
	if(S_ISDIR(mode))return "directory";
	if(S_ISLNK(mode))return "symbolic link";
	if(S_ISCHR(mode))return "character special file";
	if(S_ISBLK(mode))return "block special file";
	if(S_ISFIFO(mode))return "fifo";
	if(S_ISSOCK(mode))return "socket";
	return "unknown";
}

static void mode_text(mode_t mode,char out[11]){
	static const char bits[]="rwxrwxrwx";
	int i;
	out[0]=S_ISDIR(mode)?'d':S_ISLNK(mode)?'l':S_ISCHR(mode)?'c':
		S_ISBLK(mode)?'b':S_ISFIFO(mode)?'p':S_ISSOCK(mode)?'s':'-';
	for(i=0;i<9;i++)out[i+1]=(mode&(0400>>i))?bits[i]:'-';
	if(mode&S_ISUID)out[3]=(mode&0100)?'s':'S';
	if(mode&S_ISGID)out[6]=(mode&0010)?'s':'S';
	if(mode&S_ISVTX)out[9]=(mode&0001)?'t':'T';
	out[10]=0;
}

static int emit_bytes(const char*data,size_t length){
	return full_write(1,data,length);
}

static int make_spec(
	char out[64],const char*begin,const char*end,const char*conversion
){
	size_t prefix=(size_t)(end-begin),suffix=strlen(conversion);
	if(prefix+suffix+1>64){errno=EOVERFLOW;return -1;}
	memcpy(out,begin,prefix);
	memcpy(out+prefix,conversion,suffix+1);
	return 0;
}

static int emit_string(
	const char*begin,const char*end,const char*value
){
	char spec[64],*formatted=NULL;
	int length,status;
	if(make_spec(spec,begin,end,"s")<0)return -1;
	length=asprintf(&formatted,spec,value);
	if(length<0||!formatted)return -1;
	status=emit_bytes(formatted,(size_t)length);
	free(formatted);
	return status;
}

static int emit_ull(
	const char*begin,const char*end,const char*conversion,
	unsigned long long value
){
	char spec[64],*formatted=NULL;
	int length,status;
	if(make_spec(spec,begin,end,conversion)<0)return -1;
	length=asprintf(&formatted,spec,value);
	if(length<0||!formatted)return -1;
	status=emit_bytes(formatted,(size_t)length);
	free(formatted);
	return status;
}

static int emit_ll(
	const char*begin,const char*end,const char*conversion,long long value
){
	char spec[64],*formatted=NULL;
	int length,status;
	if(make_spec(spec,begin,end,conversion)<0)return -1;
	length=asprintf(&formatted,spec,value);
	if(length<0||!formatted)return -1;
	status=emit_bytes(formatted,(size_t)length);
	free(formatted);
	return status;
}

static int emit_printf_escape(const char**at){
	const char*p=*at;
	unsigned value=0;
	int digits=0;
	char ch;
	if(*p!='\\')return emit_bytes(p++,1)<0?-1:(*at=p,0);
	p++;
	switch(*p){
		case 'a':ch='\a';p++;break;
		case 'b':ch='\b';p++;break;
		case 'e':ch=27;p++;break;
		case 'f':ch='\f';p++;break;
		case 'n':ch='\n';p++;break;
		case 'r':ch='\r';p++;break;
		case 't':ch='\t';p++;break;
		case 'v':ch='\v';p++;break;
		case '\\':ch='\\';p++;break;
		case '0':
			p++;
			while(digits<3&&*p>='0'&&*p<='7'){
				value=value*8+(unsigned)(*p++-'0');digits++;
			}
			ch=(char)value;
			break;
		case 'x':
			p++;
			while(digits<2&&isxdigit((unsigned char)*p)){
				value=value*16+(unsigned)(isdigit((unsigned char)*p)?
					*p-'0':tolower((unsigned char)*p)-'a'+10);
				p++;digits++;
			}
			if(!digits){
				if(emit_bytes("\\x",2)<0)return -1;
				*at=p;return 0;
			}
			ch=(char)value;
			break;
		case 0:ch='\\';break;
		default:
			if(emit_bytes("\\",1)<0)return -1;
			ch=*p++;
			break;
	}
	*at=p;
	return emit_bytes(&ch,1);
}

static int stat_format(
	const char*fmt,const char*path,const struct stat*st,bool escapes
){
	char mode[11],target[2048];
	const char*p=fmt;
	mode_text(st->st_mode,mode);
	while(*p){
		const char*begin,*conversion;
		char prefix=0,directive;
		ssize_t n;
		if(escapes&&*p=='\\'){
			if(emit_printf_escape(&p)<0)return -1;
			continue;
		}
		if(*p!='%'){
			if(emit_bytes(p++,1)<0)return -1;
			continue;
		}
		begin=p++;
		if(*p=='%'){
			if(emit_bytes(p++,1)<0)return -1;
			continue;
		}
		while(*p=='#'||*p=='0'||*p=='-'||*p=='+'||*p==' ')p++;
		while(isdigit((unsigned char)*p))p++;
		if(*p=='.'){
			p++;
			while(isdigit((unsigned char)*p))p++;
		}
		conversion=p;
		if((*p=='H'||*p=='L')&&(p[1]=='d'||p[1]=='r'))prefix=*p++;
		if(!*p){
			if(emit_bytes(begin,(size_t)(p-begin))<0)return -1;
			break;
		}
		directive=*p++;
		switch(directive){
			case 'a':
				if(prefix||emit_ull(begin,conversion,"llo",st->st_mode&07777)<0)return -1;
				break;
			case 'A':
				if(prefix||emit_string(begin,conversion,mode)<0)return -1;
				break;
			case 'b':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_blocks)<0)return -1;
				break;
			case 'B':
				if(prefix||emit_ull(begin,conversion,"llu",512)<0)return -1;
				break;
			case 'd':
				if(emit_ull(begin,conversion,"llu",prefix=='H'?major(st->st_dev):
					prefix=='L'?minor(st->st_dev):st->st_dev)<0)return -1;
				break;
			case 'D':
				if(prefix||emit_ull(begin,conversion,"llx",st->st_dev)<0)return -1;
				break;
			case 'f':
				if(prefix||emit_ull(begin,conversion,"llx",st->st_mode)<0)return -1;
				break;
			case 'F':
				if(prefix||emit_string(begin,conversion,file_type(st->st_mode))<0)return -1;
				break;
			case 'g':
				if(prefix||emit_ull(begin,conversion,"llu",st->st_gid)<0)return -1;
				break;
			case 'G':
				if(prefix||emit_string(begin,conversion,st->st_gid?"UNKNOWN":"root")<0)return -1;
				break;
			case 'h':
				if(prefix||emit_ull(begin,conversion,"llu",st->st_nlink)<0)return -1;
				break;
			case 'i':
				if(prefix||emit_ull(begin,conversion,"llu",st->st_ino)<0)return -1;
				break;
			case 'n':
				if(prefix||emit_string(begin,conversion,path)<0)return -1;
				break;
			case 'N':{
				char*quoted=NULL;
				n=readlink(path,target,sizeof(target)-1);
				if(n>=0){
					target[n]=0;
					if(asprintf(&quoted,"'%s' -> '%s'",path,target)<0)return -1;
				}else if(asprintf(&quoted,"'%s'",path)<0)return -1;
				n=prefix?-1:emit_string(begin,conversion,quoted);
				free(quoted);
				if(n<0)return -1;
				break;
			}
			case 'o':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_blksize)<0)return -1;
				break;
			case 'r':
				if(emit_ull(begin,conversion,"llu",prefix=='H'?major(st->st_rdev):
					prefix=='L'?minor(st->st_rdev):st->st_rdev)<0)return -1;
				break;
			case 'R':
				if(prefix||emit_ull(begin,conversion,"llx",st->st_rdev)<0)return -1;
				break;
			case 's':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_size)<0)return -1;
				break;
			case 't':
				if(prefix||emit_ull(begin,conversion,"llx",major(st->st_rdev))<0)return -1;
				break;
			case 'T':
				if(prefix||emit_ull(begin,conversion,"llx",minor(st->st_rdev))<0)return -1;
				break;
			case 'u':
				if(prefix||emit_ull(begin,conversion,"llu",st->st_uid)<0)return -1;
				break;
			case 'U':
				if(prefix||emit_string(begin,conversion,st->st_uid?"UNKNOWN":"root")<0)return -1;
				break;
			case 'w':
				if(prefix||emit_string(begin,conversion,"-")<0)return -1;
				break;
			case 'W':
				if(prefix||emit_ll(begin,conversion,"lld",0)<0)return -1;
				break;
			case 'X':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_atime)<0)return -1;
				break;
			case 'Y':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_mtime)<0)return -1;
				break;
			case 'Z':
				if(prefix||emit_ll(begin,conversion,"lld",st->st_ctime)<0)return -1;
				break;
			default:
				if(emit_bytes("?",1)<0)return -1;
				break;
		}
	}
	return 0;
}

int stat_main(int argc,char**argv){
	static const struct option long_options[]={
		{"dereference",no_argument,NULL,'L'},
		{"format",required_argument,NULL,'c'},
		{"help",no_argument,NULL,1},
		{"printf",required_argument,NULL,2},
		{"terse",no_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	static const char terse_format[]=
		"%n %s %b %f %u %g %D %i %h %t %T %X %Y %Z %W %o";
	bool follow=false,escapes=false,newline=false;
	const char*format=NULL;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"Lc:t",long_options,NULL))!=-1)switch(option){
		case 'L':follow=true;break;
		case 'c':format=optarg;escapes=false;newline=true;break;
		case 't':format=terse_format;escapes=false;newline=true;break;
		case 1:return toolbox_print_help("stat")<0?1:0;
		case 2:format=optarg;escapes=true;newline=false;break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		struct stat st;
		char mode[11];
		if((follow?stat(argv[optind],&st):lstat(argv[optind],&st))<0){
			perror_msg(argv[optind]);status=1;continue;
		}
		if(format){
			if(stat_format(format,argv[optind],&st,escapes)<0||
			   (newline&&emit_bytes("\n",1)<0)){
				perror_msg(NULL);return 1;
			}
			continue;
		}
		mode_text(st.st_mode,mode);
		if(printf("  File: ")<0||stat_format("%N",argv[optind],&st,false)<0||
		   printf("\n  Size: %-10lld Blocks: %-10lld IO Block: %-6d %s\n",
			st.st_size,st.st_blocks,st.st_blksize,file_type(st.st_mode))<0||
		   printf("Device: %u,%u Inode: %-10llu Links: %u\n",
			major(st.st_dev),minor(st.st_dev),st.st_ino,st.st_nlink)<0||
		   printf("Access: (%04o/%s)  Uid: (%5u/%s)   Gid: (%5u/%s)\n",
			st.st_mode&07777,mode,st.st_uid,st.st_uid?"UNKNOWN":"root",
			st.st_gid,st.st_gid?"UNKNOWN":"root")<0||
		   printf("Access: %lld\nModify: %lld\nChange: %lld\n",
			st.st_atime,st.st_mtime,st.st_ctime)<0){
			perror_msg(NULL);return 1;
		}
	}
	return status;
}
