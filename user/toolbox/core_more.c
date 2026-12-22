/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef struct byte_buffer{
	unsigned char*data;
	size_t length,capacity;
}byte_buffer;

static int buffer_read_fd(int fd,byte_buffer*buffer){
	for(;;){
		ssize_t got;
		if(buffer->capacity-buffer->length<2048){
			size_t capacity=buffer->capacity?buffer->capacity*2:4096;
			unsigned char*data;
			if(capacity<buffer->capacity){errno=ENOMEM;return -1;}
			if(!(data=realloc(buffer->data,capacity)))return -1;
			buffer->data=data,buffer->capacity=capacity;
		}
		got=read(fd,buffer->data+buffer->length,buffer->capacity-buffer->length);
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got)return 0;
		buffer->length+=(size_t)got;
	}
}

static int open_input(const char*path){
	return !path||!strcmp(path,"-")?STDIN_FILENO:open(path,O_RDONLY);
}

static int close_input(int fd,const char*path){
	return fd!=STDIN_FILENO&&path&&strcmp(path,"-")?close(fd):0;
}

static int parse_unsigned_value(const char*text,unsigned long long limit,
	unsigned long long*out){
	unsigned long long value;
	if(!text||!*text||*text<'0'||*text>'9'||!parse_ull(text,&value,10)||value>limit)
		return -1;
	*out=value;
	return 0;
}

static const char base32_alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

static int base32_value(unsigned char value){
	if(value>='A'&&value<='Z')return value-'A';
	if(value>='a'&&value<='z')return value-'a';
	if(value>='2'&&value<='7')return value-'2'+26;
	return -1;
}

static int base32_encode(const unsigned char*data,size_t length,unsigned wrap){
	unsigned accumulator=0,bits=0,column=0;
	for(size_t i=0;i<length;i++){
		accumulator=(accumulator<<8)|data[i];
		bits+=8;
		while(bits>=5){
			char out=base32_alphabet[(accumulator>>(bits-5))&31];
			if(full_write(1,&out,1)<0)return -1;
			bits-=5;
			if(wrap&&++column==wrap){if(full_write(1,"\n",1)<0)return -1;column=0;}
		}
	}
	if(bits){
		char out=base32_alphabet[(accumulator<<(5-bits))&31];
		if(full_write(1,&out,1)<0)return -1;
		if(wrap&&++column==wrap){if(full_write(1,"\n",1)<0)return -1;column=0;}
	}
	{
		size_t symbols=(length*8+4)/5;
		while(symbols%8){
			if(full_write(1,"=",1)<0)return -1;
			symbols++;
			if(wrap&&++column==wrap){if(full_write(1,"\n",1)<0)return -1;column=0;}
		}
	}
	return (!wrap||!column)||full_write(1,"\n",1)>=0?0:-1;
}

static int base32_decode(const unsigned char*data,size_t length,bool ignore){
	uint64_t accumulator=0;
	unsigned bits=0;
	bool padded=false;
	for(size_t i=0;i<length;i++){
		unsigned char byte=data[i];
		int value=base32_value(byte);
		if(value<0){
			if(byte=='=' ){padded=true;continue;}
			if(byte=='\n'||byte=='\r'||(ignore&&isspace(byte)))continue;
			if(ignore)continue;
			errno=EINVAL;return -1;
		}
		if(padded){errno=EINVAL;return -1;}
		accumulator=(accumulator<<5)|(unsigned)value;
		bits+=5;
		if(bits>=8){
			unsigned char out=(unsigned char)(accumulator>>(bits-8));
			if(full_write(1,&out,1)<0)return -1;
			bits-=8;
			if(bits)accumulator&=((UINT64_C(1)<<bits)-1);
			else accumulator=0;
		}
	}
	if(bits&&accumulator){errno=EINVAL;return -1;}
	return 0;
}

int base32_main(int argc,char**argv){
	static const struct option long_options[]={
		{"decode",no_argument,NULL,'d'},
		{"help",no_argument,NULL,1},
		{"ignore-garbage",no_argument,NULL,'i'},
		{"wrap",required_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	byte_buffer buffer={0};
	bool decode=false,ignore=false;
	unsigned wrap=76;
	unsigned long long number;
	const char*path=NULL;
	int option,fd,result=1;
	optind=0;
	while((option=getopt_long(argc,argv,"diw:",long_options,NULL))!=-1)switch(option){
		case 'd':decode=true;break;
		case 'i':ignore=true;break;
		case 'w':
			if(parse_unsigned_value(optarg,INT_MAX,&number)<0){
				error_msg("invalid wrap size '%s'",optarg);return 1;
			}
			wrap=(unsigned)number;break;
		case 1:return toolbox_print_help("base32")<0?1:0;
		default:return 1;
	}
	if(argc-optind>1){error_msg("extra operand '%s'",argv[optind+1]);return 1;}
	if(optind<argc)path=argv[optind];
	if((fd=open_input(path))<0){perror_msg(path);return 1;}
	if(buffer_read_fd(fd,&buffer)<0){perror_msg(path);goto out;}
	if(close_input(fd,path)<0){fd=-1;perror_msg(path);goto out;}
	fd=-1;
	if((decode?base32_decode(buffer.data,buffer.length,ignore):
	   base32_encode(buffer.data,buffer.length,wrap))<0){perror_msg(path);goto out;}
	result=0;
	out:
	if(fd>=0)(void)close_input(fd,path);
	free(buffer.data);
	return result;
}

static uint32_t posix_crc_update(uint32_t crc,unsigned char byte){
	crc^=(uint32_t)byte<<24;
	for(unsigned bit=0;bit<8;bit++)
		crc=(crc&UINT32_C(0x80000000))?(crc<<1)^UINT32_C(0x04c11db7):crc<<1;
	return crc;
}

static int cksum_file(const char*path,bool named){
	unsigned char data[2048];
	uint64_t length=0,value;
	uint32_t crc=0;
	int fd=open_input(path);
	if(fd<0){perror_msg(path);return 1;}
	for(;;){
		ssize_t got=read(fd,data,sizeof(data));
		if(got<0&&errno==EINTR)continue;
		if(got<0){perror_msg(path);close_input(fd,path);return 1;}
		if(!got)break;
		for(ssize_t i=0;i<got;i++)crc=posix_crc_update(crc,data[i]);
		length+=(uint64_t)got;
	}
	if(close_input(fd,path)<0){perror_msg(path);return 1;}
	for(value=length;value;value>>=8)crc=posix_crc_update(crc,(unsigned char)value);
	crc=~crc;
	if(printf(named?"%u %llu %s\n":"%u %llu\n",crc,
	   (unsigned long long)length,path)<0){perror_msg(NULL);return 1;}
	return 0;
}

int cksum_main(int argc,char**argv){
	static const struct option long_options[]={
		{"algorithm",required_argument,NULL,'a'},
		{"help",no_argument,NULL,1},
		{"untagged",no_argument,NULL,2},
		{NULL,0,NULL,0},
	};
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"a:",long_options,NULL))!=-1)switch(option){
		case 'a':
			if(strcmp(optarg,"crc")){error_msg("unsupported algorithm '%s'",optarg);return 1;}
			break;
		case 1:return toolbox_print_help("cksum")<0?1:0;
		case 2:break;
		default:return 1;
	}
	if(optind==argc)return cksum_file(NULL,false);
	for(;optind<argc;optind++)status|=cksum_file(argv[optind],true);
	return status;
}

static int sum_file(const char*path,bool sysv,bool named){
	unsigned char data[2048];
	uint64_t length=0;
	uint32_t value=0;
	int fd=open_input(path);
	if(fd<0){perror_msg(path);return 1;}
	for(;;){
		ssize_t got=read(fd,data,sizeof(data));
		if(got<0&&errno==EINTR)continue;
		if(got<0){perror_msg(path);close_input(fd,path);return 1;}
		if(!got)break;
		for(ssize_t i=0;i<got;i++)if(sysv)value+=data[i];
		else value=((value&1)<<15)+(value>>1)+data[i],value&=0xffff;
		length+=(uint64_t)got;
	}
	if(close_input(fd,path)<0){perror_msg(path);return 1;}
	if(sysv)value=(value&0xffff)+(value>>16),value=(value&0xffff)+(value>>16);
	if(sysv){
		uint64_t blocks=(length+511)/512;
		if(printf(named?"%u %llu %s\n":"%u %llu\n",value&0xffff,
		   (unsigned long long)blocks,path)<0)return 1;
	}else{
		uint64_t blocks=(length+1023)/1024;
		if(printf(named?"%05u %5llu %s\n":"%05u %5llu\n",value&0xffff,
		   (unsigned long long)blocks,path)<0)return 1;
	}
	return 0;
}

int sum_main(int argc,char**argv){
	static const struct option long_options[]={{"help",no_argument,NULL,1},{NULL,0,NULL,0}};
	bool sysv=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"rs",long_options,NULL))!=-1)switch(option){
		case 'r':sysv=false;break;
		case 's':sysv=true;break;
		case 1:return toolbox_print_help("sum")<0?1:0;
		default:return 1;
	}
	if(optind==argc)return sum_file(NULL,sysv,false);
	for(;optind<argc;optind++)status|=sum_file(argv[optind],sysv,true);
	return status;
}

int factor_main(int argc,char**argv){
	static const struct option long_options[]={{"help",no_argument,NULL,1},{NULL,0,NULL,0}};
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"",long_options,NULL))!=-1)
		if(option==1)return toolbox_print_help("factor")<0?1:0;else return 1;
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		unsigned long long value,remaining,divisor;
		if(parse_unsigned_value(argv[optind],ULONG_LONG_MAX,&value)<0){
			error_msg("'%s' is not a valid positive integer",argv[optind]);status=1;continue;
		}
		printf("%llu:",value);
		remaining=value;
		while(remaining&&!(remaining&1)){printf(" 2");remaining/=2;}
		for(divisor=3;divisor<=remaining/divisor;divisor+=2)
			while(remaining%divisor==0){printf(" %llu",divisor);remaining/=divisor;}
		if(remaining>1)printf(" %llu",remaining);
		if(putchar('\n')<0){perror_msg(NULL);return 1;}
	}
	return status;
}

static int alias_ls(int argc,char**argv,const char*name,const char*default_option){
	char**arguments;
	int result;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--"))break;
		if(!strcmp(argv[i],"--help"))return toolbox_print_help(name)<0?1:0;
	}
	if(!(arguments=calloc((size_t)argc+2,sizeof(*arguments)))){perror_msg(NULL);return 1;}
	arguments[0]=argv[0],arguments[1]=(char*)default_option;
	for(int i=1;i<argc;i++)arguments[i+1]=argv[i];
	result=ls_main(argc+1,arguments);
	free(arguments);
	return result;
}

int dir_main(int argc,char**argv){return alias_ls(argc,argv,"dir","-C");}
int vdir_main(int argc,char**argv){return alias_ls(argc,argv,"vdir","-l");}

typedef enum realpath_mode{
	REALPATH_FINAL,
	REALPATH_EXISTING,
	REALPATH_LEXICAL,
}realpath_mode;

static int lexical_absolute(const char*path,char**out,size_t*length){
	typedef struct lexical_work{char input[4096],result[4096];}lexical_work;
	lexical_work*work;
	char*save=NULL,*part;
	size_t used;
	if(!path||!*path){errno=ENOENT;return -1;}
	if(!(work=malloc(sizeof(*work))))return -1;
	if(path[0]=='/')strlcpy(work->input,path,sizeof(work->input));
	else{
		if(!getcwd(work->result,sizeof(work->result)))goto fail;
		if(join_path(work->input,sizeof(work->input),work->result,path)<0)goto fail;
	}
	strlcpy(work->result,"/",sizeof(work->result));
	for(part=strtok_r(work->input,"/",&save);part;part=strtok_r(NULL,"/",&save)){
		if(!strcmp(part,"."))continue;
		if(!strcmp(part,"..")){
			char*slash=strrchr(work->result,'/');
			if(slash&&slash!=work->result)*slash=0;
			continue;
		}
		used=strlen(work->result);
		if(used>1)work->result[used++]='/';
		if(used+strlen(part)>=sizeof(work->result)){errno=ENAMETOOLONG;goto fail;}
		strlcpy(work->result+used,part,sizeof(work->result)-used);
	}
	if(!(*out=strdup(work->result)))goto fail;
	*length=strlen(*out);
	free(work);
	return 0;
	fail:
	free(work);
	return -1;
}

int realpath_main(int argc,char**argv){
	static const struct option long_options[]={
		{"canonicalize",no_argument,NULL,'E'},
		{"canonicalize-existing",no_argument,NULL,'e'},
		{"canonicalize-missing",no_argument,NULL,'m'},
		{"help",no_argument,NULL,1},
		{"logical",no_argument,NULL,'L'},
		{"no-symlinks",no_argument,NULL,'s'},
		{"physical",no_argument,NULL,'P'},
		{"quiet",no_argument,NULL,'q'},
		{"strip",no_argument,NULL,'s'},
		{"zero",no_argument,NULL,'z'},
		{NULL,0,NULL,0},
	};
	realpath_mode mode=REALPATH_FINAL;
	bool quiet=false,zero=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"EeLmPqsz",long_options,NULL))!=-1)switch(option){
		case 'E':mode=REALPATH_FINAL;break;
		case 'e':mode=REALPATH_EXISTING;break;
		case 'L':case 'm':case 's':mode=REALPATH_LEXICAL;break;
		case 'P':if(mode==REALPATH_LEXICAL)mode=REALPATH_FINAL;break;
		case 'q':quiet=true;break;
		case 'z':zero=true;break;
		case 1:return toolbox_print_help("realpath")<0?1:0;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		char*resolved=NULL;
		size_t length=0;
		int error=mode==REALPATH_EXISTING?
			canonicalize_existing_path(argv[optind],&resolved,&length):
			mode==REALPATH_FINAL?canonicalize_final_path(argv[optind],&resolved,&length):
			lexical_absolute(argv[optind],&resolved,&length);
		if(error<0){if(!quiet)perror_msg(argv[optind]);status=1;continue;}
		if(full_write(1,resolved,length)<0||full_write(1,zero?"\0":"\n",1)<0){
			free(resolved);perror_msg(NULL);return 1;
		}
		free(resolved);
	}
	return status;
}

static bool portable_character(unsigned char c){
	return isalnum(c)||strchr("._-/",c)!=NULL;
}

int pathchk_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,1},
		{"portability",no_argument,NULL,2},
		{NULL,0,NULL,0},
	};
	bool portable=false,strict=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"pP",long_options,NULL))!=-1)switch(option){
		case 'p':portable=true;break;
		case 'P':strict=true;break;
		case 1:return toolbox_print_help("pathchk")<0?1:0;
		case 2:portable=strict=true;break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		const char*path=argv[optind],*component=path;
		size_t path_length=strlen(path);
		if(!path_length||(strict&&strstr(path,"//"))){
			error_msg("empty file name component in '%s'",path);status=1;continue;
		}
		if(portable&&path_length>255){
			error_msg("limit 255 exceeded by length %zu of file name '%s'",path_length,path);
			status=1;
		}
		for(const char*at=path;;at++)if(!*at||*at=='/'){
			size_t length=(size_t)(at-component);
			if(portable&&length>14){
				error_msg("limit 14 exceeded by length %zu of component '%.*s'",
				   length,(int)length,component);status=1;
			}
			if(strict&&length&&component[0]=='-'){
				error_msg("leading '-' in a component of file name '%s'",path);status=1;
			}
			if(!*at)break;
			component=at+1;
		}
		if(portable)for(const unsigned char*at=(const unsigned char*)path;*at;at++)
			if(!portable_character(*at)){
				error_msg("nonportable character '%c' in file name '%s'",*at,path);
				status=1;break;
			}
	}
	return status;
}

typedef struct account_record{
	char name[64];
	unsigned uid,gid;
}account_record;

static int account_lookup(const char*requested,account_record*record){
	char*file=read_all("/etc/passwd",NULL),*line,*save=NULL;
	unsigned long long numeric;
	bool by_id=requested&&parse_unsigned_value(requested,UINT_MAX,&numeric)==0;
	if(!file)return -1;
	for(line=strtok_r(file,"\n",&save);line;line=strtok_r(NULL,"\n",&save)){
		char*fields[5]={0},*at=line;
		for(unsigned i=0;i<5;i++){
			fields[i]=at;
			if(i<4){if(!(at=strchr(at,':')))break;*at++=0;}
		}
		if(!fields[4])continue;
		if((by_id&&(unsigned)strtoul(fields[2],NULL,10)==(unsigned)numeric)||
		   (!by_id&&requested&&!strcmp(fields[0],requested))||!requested){
			strlcpy(record->name,fields[0],sizeof(record->name));
			record->uid=(unsigned)strtoul(fields[2],NULL,10);
			record->gid=(unsigned)strtoul(fields[3],NULL,10);
			free(file);return 0;
		}
	}
	free(file);errno=ENOENT;return -1;
}

static int group_list_add(gid_t**list,size_t*count,size_t*capacity,gid_t gid){
	for(size_t i=0;i<*count;i++)if((*list)[i]==gid)return 0;
	if(*count>=*capacity){
		size_t next=*capacity?*capacity*2:8;
		gid_t*resized=realloc(*list,next*sizeof(*resized));
		if(!resized)return -1;
		*list=resized,*capacity=next;
	}
	(*list)[(*count)++]=gid;
	return 0;
}

static int process_groups(gid_t rgid,gid_t egid,bool all,gid_t**groups,size_t*count){
	gid_t*raw=NULL,*list=NULL;
	size_t n=0,capacity=0;
	int total=getgroups(0,NULL),got;
	if(total<0)return -1;
	if(total){
		raw=malloc((size_t)total*sizeof(*raw));
		if(!raw){errno=ENOMEM;return -1;}
	}
	got=total?getgroups(total,raw):0;
	if(got<0){int saved=errno;free(raw);errno=saved;return -1;}
	if(got>total){free(raw);errno=EIO;return -1;}
	if(all&&group_list_add(&list,&n,&capacity,rgid)<0)goto fail;
	if(group_list_add(&list,&n,&capacity,egid)<0)goto fail;
	for(int i=0;i<got;i++)
		if(group_list_add(&list,&n,&capacity,raw[i])<0)goto fail;
	free(raw);
	*groups=list,*count=n;
	return 0;
fail:
	{
		int saved=errno;
		free(raw);free(list);errno=saved;
		return -1;
	}
}

static int account_groups(const account_record*account,gid_t**groups,size_t*count){
	char*file=read_all("/etc/group",NULL),*line,*save=NULL;
	gid_t*list=NULL;
	size_t n=0,capacity=0;
	if(!file){
		if(group_list_add(&list,&n,&capacity,(gid_t)account->gid)<0)return -1;
		*groups=list,*count=n;
		return 0;
	}
	if(group_list_add(&list,&n,&capacity,(gid_t)account->gid)<0)goto fail;
	for(line=strtok_r(file,"\n",&save);line;line=strtok_r(NULL,"\n",&save)){
		char*fields[4]={0},*at=line;
		for(unsigned i=0;i<4;i++){
			fields[i]=at;
			if(i<3){if(!(at=strchr(at,':')))break;*at++=0;}
		}
		if(!fields[3])continue;
		unsigned gid=(unsigned)strtoul(fields[2],NULL,10);
		for(char*member=fields[3],*comma;member&&*member;member=comma?comma+1:NULL){
			comma=strchr(member,',');
			if(comma)*comma=0;
			if(strcmp(member,account->name))continue;
			if(group_list_add(&list,&n,&capacity,(gid_t)gid)<0)goto fail;
			break;
		}
	}
	free(file);
	*groups=list,*count=n;
	return 0;
fail:
	{
		int saved=errno;
		free(file);free(list);errno=saved;
		return -1;
	}
}

static int print_id(unsigned id,const char*path,bool names,bool zero){
	int status=0;
	if(names){
		char*name=lookup_account_name(path,id);
		if(name){fputs(name,stdout);free(name);}
		else{
			printf("%u",id);
			error_msg("cannot find name for %s ID %u",
				!strcmp(path,"/etc/group")?"group":"user",id);
			status=1;
		}
	}else printf("%u",id);
	putchar(zero?'\0':'\n');
	return status;
}

static void print_id_with_name(unsigned id,const char*path){
	char*name=lookup_account_name(path,id);
	printf("%u",id);
	if(name){printf("(%s)",name);free(name);}
}

static int print_group_ids(const gid_t*groups,size_t count,bool names,bool zero){
	int status=0;
	for(size_t i=0;i<count;i++){
		if(names){
			char*name=lookup_account_name("/etc/group",(unsigned)groups[i]);
			if(name){fputs(name,stdout);free(name);}
			else{
				printf("%u",(unsigned)groups[i]);
				error_msg("cannot find name for group ID %u",
					(unsigned)groups[i]);
				status=1;
			}
		}else printf("%u",(unsigned)groups[i]);
		if(i+1<count)putchar(zero?'\0':' ');
		else putchar(zero?'\0':'\n');
	}
	return status;
}

static void print_default_id(uid_t ruid,uid_t euid,gid_t rgid,gid_t egid,
	const gid_t*groups,size_t count){
	fputs("uid=",stdout);
	print_id_with_name((unsigned)ruid,"/etc/passwd");
	fputs(" gid=",stdout);
	print_id_with_name((unsigned)rgid,"/etc/group");
	if(euid!=ruid){
		fputs(" euid=",stdout);
		print_id_with_name((unsigned)euid,"/etc/passwd");
	}
	if(egid!=rgid){
		fputs(" egid=",stdout);
		print_id_with_name((unsigned)egid,"/etc/group");
	}
	fputs(" groups=",stdout);
	for(size_t i=0;i<count;i++){
		print_id_with_name((unsigned)groups[i],"/etc/group");
		if(i+1<count)putchar(',');
	}
	putchar('\n');
}

int id_main(int argc,char**argv){
	static const struct option long_options[]={
		{"group",no_argument,NULL,'g'},
		{"groups",no_argument,NULL,'G'},
		{"help",no_argument,NULL,1},
		{"name",no_argument,NULL,'n'},
		{"real",no_argument,NULL,'r'},
		{"user",no_argument,NULL,'u'},
		{"zero",no_argument,NULL,'z'},
		{NULL,0,NULL,0},
	};
	bool user=false,group=false,groups=false,name=false,real=false,zero=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"aGgnruz",long_options,NULL))!=-1)switch(option){
		case 'a':break;
		case 'G':groups=true;break;
		case 'g':group=true;break;
		case 'n':name=true;break;
		case 'r':real=true;break;
		case 'u':user=true;break;
		case 'z':zero=true;break;
		case 1:return toolbox_print_help("id")<0?1:0;
		default:return 1;
	}
	if((user?1:0)+(group?1:0)+(groups?1:0)>1){
		error_msg("cannot print \"only\" of more than one choice");return 1;
	}
	if(!user&&!group&&!groups&&(name||real)){
		error_msg("printing only names or real IDs requires -u, -g, or -G");return 1;
	}
	if(zero&&!user&&!group&&!groups){error_msg("option --zero not permitted in default format");return 1;}
	if(optind==argc){
		uid_t ruid,euid,suid;
		gid_t rgid,egid,sgid,*list=NULL;
		size_t count=0;
		if(getresuid(&ruid,&euid,&suid)<0){perror_msg("getresuid");return 1;}
		if(getresgid(&rgid,&egid,&sgid)<0){perror_msg("getresgid");return 1;}
		if(user){
			return print_id((unsigned)(real?ruid:euid),"/etc/passwd",name,zero);
		}
		if(group){
			return print_id((unsigned)(real?rgid:egid),"/etc/group",name,zero);
		}
		if(process_groups(rgid,egid,groups,&list,&count)<0){
			perror_msg("getgroups");return 1;
		}
		if(groups)status=print_group_ids(list,count,name,zero);
		else print_default_id(ruid,euid,rgid,egid,list,count);
		free(list);
		return status;
	}
	for(;optind<argc;optind++){
		account_record found;
		gid_t*list=NULL;
		size_t count=0;
		if(account_lookup(argv[optind],&found)<0){
			error_msg("'%s': no such user",argv[optind]);status=1;continue;
		}
		if(user)status|=print_id(found.uid,"/etc/passwd",name,zero);
		else if(group)status|=print_id(found.gid,"/etc/group",name,zero);
		else{
			if(account_groups(&found,&list,&count)<0){
				perror_msg("/etc/group");status=1;continue;
			}
			if(groups)status|=print_group_ids(list,count,name,zero);
			else print_default_id(found.uid,found.uid,found.gid,found.gid,list,count);
			free(list);
		}
	}
	return status;
}

int groups_main(int argc,char**argv){
	static const struct option long_options[]={{"help",no_argument,NULL,1},{NULL,0,NULL,0}};
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"",long_options,NULL))!=-1)
		if(option==1)return toolbox_print_help("groups")<0?1:0;else return 1;
	if(optind==argc){puts("root");return 0;}
	for(;optind<argc;optind++){
		account_record found;
		if(account_lookup(argv[optind],&found)<0){
			error_msg("'%s': no such user",argv[optind]);status=1;continue;
		}
		printf("%s : root\n",found.name);
	}
	return status;
}

static int no_operand_help(int argc,char**argv,const char*name){
	bool ended=false;
	for(int i=1;i<argc;i++){
		if(!ended&&!strcmp(argv[i],"--help"))return toolbox_print_help(name)<0?-1:1;
		if(!ended&&!strcmp(argv[i],"--")){ended=true;continue;}
		error_msg("extra operand '%s'",argv[i]);return -1;
	}
	return 0;
}

int whoami_main(int argc,char**argv){
	account_record current;
	int parsed=no_operand_help(argc,argv,"whoami");
	if(parsed)return parsed>0?0:1;
	if(account_lookup(NULL,&current)<0){perror_msg("/etc/passwd");return 1;}
	return printf("%s\n",current.name)<0?1:0;
}

int logname_main(int argc,char**argv){
	account_record current;
	const char*name;
	int parsed=no_operand_help(argc,argv,"logname");
	if(parsed)return parsed>0?0:1;
	name=env_get(environ,"LOGNAME");
	if(!name||!*name){
		if(account_lookup(NULL,&current)<0){perror_msg("/etc/passwd");return 1;}
		name=current.name;
	}
	return printf("%s\n",name)<0?1:0;
}

int hostid_main(int argc,char**argv){
	unsigned char bytes[4]={0};
	uint32_t id=0;
	int parsed=no_operand_help(argc,argv,"hostid"),fd;
	if(parsed)return parsed>0?0:1;
	if((fd=open("/etc/hostid",O_RDONLY))>=0){
		ssize_t got=read(fd,bytes,sizeof(bytes));
		close(fd);
		if(got==4)memcpy(&id,bytes,sizeof(id));
	}
	return printf("%08x\n",id)<0?1:0;
}

static unsigned cpu_count(void){
	char*text=read_all("/proc/cpuinfo",NULL),*at;
	unsigned count=0;
	if(!text)return 1;
	for(at=text;*at;){
		char*end=strchrnul(at,'\n');
		if((size_t)(end-at)>=9&&!memcmp(at,"processor",9))count++;
		at=*end?end+1:end;
	}
	free(text);
	return count?:1;
}

int nproc_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"help",no_argument,NULL,1},
		{"ignore",required_argument,NULL,'i'},
		{NULL,0,NULL,0},
	};
	unsigned long long ignore=0;
	unsigned count;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"ai:",long_options,NULL))!=-1)switch(option){
		case 'a':break;
		case 'i':
			if(parse_unsigned_value(optarg,UINT_MAX,&ignore)<0){
				error_msg("invalid number '%s'",optarg);return 1;
			}
			break;
		case 1:return toolbox_print_help("nproc")<0?1:0;
		default:return 1;
	}
	if(optind<argc){error_msg("extra operand '%s'",argv[optind]);return 1;}
	count=cpu_count();
	count=ignore>=count?1:count-(unsigned)ignore;
	return printf("%u\n",count)<0?1:0;
}

int sync_main(int argc,char**argv){
	static const struct option long_options[]={
		{"data",no_argument,NULL,'d'},
		{"file-system",no_argument,NULL,'f'},
		{"help",no_argument,NULL,1},
		{NULL,0,NULL,0},
	};
	bool data=false,file_system=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"df",long_options,NULL))!=-1)switch(option){
		case 'd':data=true;break;
		case 'f':file_system=true;break;
		case 1:return toolbox_print_help("sync")<0?1:0;
		default:return 1;
	}
	if(data&&file_system){error_msg("cannot specify both --data and --file-system");return 1;}
	if(optind==argc){
		if(data||file_system){error_msg("option requires an argument");return 1;}
		sync();return 0;
	}
	for(;optind<argc;optind++){
		int fd=open(argv[optind],O_RDONLY);
		if(fd<0){perror_msg(argv[optind]);status=1;continue;}
		if((data?fdatasync(fd):fsync(fd))<0){perror_msg(argv[optind]);status=1;}
		if(close(fd)<0){perror_msg(argv[optind]);status=1;}
	}
	return status;
}

typedef struct du_options{
	bool all,apparent,human,inodes,separate,summarize,total,one_fs,zero,si;
	unsigned max_depth;
	uint64_t block_size;
}du_options;

static void format_size(uint64_t value,const du_options*options,char out[32]){
	if(!options->human){
		uint64_t blocks=(value+options->block_size-1)/options->block_size;
		snprintf(out,32,"%llu",(unsigned long long)blocks);
		return;
	}
	{
		static const char units[]="BKMGTPE";
		uint64_t unit=options->si?1000:1024,whole=value,tenth=0;
		unsigned power=0;
		while(whole>=unit&&power+1<sizeof(units)-1){
			tenth=(whole%unit)*10/unit;whole/=unit;power++;
		}
		if(power&&whole<10&&tenth)snprintf(out,32,"%llu.%llu%c",
		   (unsigned long long)whole,(unsigned long long)tenth,units[power]);
		else snprintf(out,32,"%llu%c",(unsigned long long)whole,units[power]);
	}
}

static int du_path(const char*path,const du_options*options,unsigned depth,
	uint64_t root_dev,uint64_t*value){
	struct stat st;
	uint64_t total;
	int status=0;
	if(lstat(path,&st)<0){perror_msg(path);return 1;}
	total=options->inodes?1:options->apparent?(uint64_t)MAX(st.st_size,0):
		(uint64_t)MAX(st.st_blocks,0)*512;
	if(S_ISDIR(st.st_mode)&&(!options->one_fs||st.st_dev==root_dev)){
		char*entries=malloc(4096),*child=malloc(4096);
		int fd=open(path,O_RDONLY|O_DIRECTORY);
		if(!entries||!child){free(entries),free(child);perror_msg(NULL);return 1;}
		if(fd<0){free(entries),free(child);perror_msg(path);return 1;}
		for(;;){
			ssize_t got=getdents64(fd,entries,4096);
			if(got<0&&errno==EINTR)continue;
			if(got<0){perror_msg(path);status=1;break;}
			if(!got)break;
			for(ssize_t at=0;at<got;){
				struct linux_dirent64*entry=(void*)(entries+at);
				uint64_t child_value=0;
				at+=entry->reclen;
				if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
				if(join_path(child,4096,path,entry->name)<0){
					perror_msg(path);status=1;continue;
				}
				status|=du_path(child,options,depth+1,root_dev,&child_value);
				if(!options->separate)total+=child_value;
			}
		}
		close(fd);
		free(entries),free(child);
	}
	if((S_ISDIR(st.st_mode)||options->all)&&!options->summarize&&depth<=options->max_depth){
		char size[32];format_size(total,options,size);
		if(printf("%s\t%s%c",size,path,options->zero?'\0':'\n')<0)status=1;
	}
	*value=total;
	return status;
}

int du_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"apparent-size",no_argument,NULL,'A'},
		{"block-size",required_argument,NULL,'B'},
		{"bytes",no_argument,NULL,'b'},
		{"help",no_argument,NULL,1},
		{"human-readable",no_argument,NULL,'h'},
		{"inodes",no_argument,NULL,2},
		{"max-depth",required_argument,NULL,'d'},
		{"one-file-system",no_argument,NULL,'x'},
		{"separate-dirs",no_argument,NULL,'S'},
		{"si",no_argument,NULL,3},
		{"summarize",no_argument,NULL,'s'},
		{"total",no_argument,NULL,'c'},
		{"null",no_argument,NULL,'0'},
		{NULL,0,NULL,0},
	};
	du_options options={.max_depth=UINT_MAX,.block_size=1024};
	unsigned long long number;
	uint64_t grand=0;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"0aAB:bcd:hkmsSx",long_options,NULL))!=-1)switch(option){
		case '0':options.zero=true;break;
		case 'a':options.all=true;break;
		case 'A':options.apparent=true;break;
		case 'B':
			if(parse_unsigned_value(optarg,UINT_MAX,&number)<0||!number){
				error_msg("invalid block size '%s'",optarg);return 1;
			}
			options.block_size=number;break;
		case 'b':options.apparent=true;options.block_size=1;break;
		case 'c':options.total=true;break;
		case 'd':
			if(parse_unsigned_value(optarg,UINT_MAX,&number)<0){
				error_msg("invalid maximum depth '%s'",optarg);return 1;
			}
			options.max_depth=(unsigned)number;break;
		case 'h':options.human=true;options.si=false;break;
		case 'k':options.block_size=1024;break;
		case 'm':options.block_size=1024*1024;break;
		case 's':options.summarize=true;options.max_depth=0;break;
		case 'S':options.separate=true;break;
		case 'x':options.one_fs=true;break;
		case 1:return toolbox_print_help("du")<0?1:0;
		case 2:options.inodes=true;break;
		case 3:options.human=options.si=true;break;
		default:return 1;
	}
	if(options.summarize&&options.all){error_msg("cannot summarize and show all entries");return 1;}
	if(optind==argc){
		struct stat root;
		uint64_t value=0;
		if(lstat(".",&root)<0){perror_msg(".");return 1;}
		status|=du_path(".",&options,0,root.st_dev,&value);
		grand+=value;
		if(options.summarize){
			char size[32];format_size(value,&options,size);
			if(printf("%s\t.%c",size,options.zero?'\0':'\n')<0)status=1;
		}
		goto total;
	}
	for(;optind<argc;optind++){
		struct stat root;
		uint64_t value=0;
		if(lstat(argv[optind],&root)<0){perror_msg(argv[optind]);status=1;continue;}
		status|=du_path(argv[optind],&options,0,root.st_dev,&value);
		grand+=value;
		if(options.summarize){
			char size[32];format_size(value,&options,size);
			if(printf("%s\t%s%c",size,argv[optind],options.zero?'\0':'\n')<0)status=1;
		}
	}
	total:
	if(options.total){
		char size[32];format_size(grand,&options,size);
		if(printf("%s\ttotal%c",size,options.zero?'\0':'\n')<0)status=1;
	}
	return status;
}
