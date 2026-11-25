// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include"../android-images/android-images.h"

#define COMMAND_MAX 4096
#define SESSION_LOCK "/run/fastbootd.lock"

/* A clean EOF is valid only between frames. */
static int transfer(int fd,void*data,size_t len,bool output){
	unsigned char*p=data;
	for(size_t done=0;done<len;){
		ssize_t n=output?write(fd,p+done,len-done):read(fd,p+done,len-done);
		if(n<0&&errno==EINTR)continue;
		if(n<0)return -1;
		if(!n)return !output&&!done?0:-1;
		done+=(size_t)n;
	}
	return 1;
}

static bool digit(char c){return c>='0'&&c<='9';}

static bool parse_size(const char*s,uint64_t*value){
	unsigned int base=10;
	uint64_t n=0;
	if(s[0]=='0'&&(s[1]=='x'||s[1]=='X')){s+=2;base=16;}
	if(!*s)return false;
	for(;*s;s++){
		unsigned int d;
		if(digit(*s))d=*s-'0';
		else if(*s>='a'&&*s<='f')d=*s-'a'+10;
		else if(*s>='A'&&*s<='F')d=*s-'A'+10;
		else return false;
		if(d>=base||n>(UINT64_MAX-d)/base)return false;
		n=n*base+d;
	}
	*value=n;
	return true;
}

static bool valid_name(const char*s,char slot){
	size_t n=strlen(s);
	if(!n||n>36)return false;
	for(size_t i=0;i<n;i++){
		char c=s[i];
		if(!digit(c)&&!(c>='a'&&c<='z')&&!(c>='A'&&c<='Z')&&c!='_')return false;
	}
	return n<2||s[n-2]!='_'||(s[n-1]!='a'&&s[n-1]!='b')||s[n-1]==slot;
}

static char*field(char**next){
	char*s=*next;
	if(s){
		*next=strchr(s,':');
		if(*next)*(*next)++=0;
	}
	return s;
}

static const char*command(int fd,char slot,bool writable,char*cmd,char result[64]){
	struct lp_request req={.slot=slot-'a',.group="default"};
	const char*invalid="FAILinvalid command",*failed="FAILpartition operation failed";
	char*op=field(&cmd),*name=field(&cmd),*arg=field(&cmd);
	uint64_t bytes=0;
	if(!name||cmd)return invalid;
	if(!strcmp(op,"getvar")){
		if(!arg){
			if(!strcmp(name,"version"))return "OKAY0.4";
			if(!strcmp(name,"is-userspace"))return "OKAYyes";
			if(!strcmp(name,"current-slot")){snprintf(result,64,"OKAY%c",slot);return result;}
			return invalid;
		}
		bool has_slot=!strcmp(name,"has-slot"),logical=has_slot||!strcmp(name,"is-logical");
		char suffixed[39];
		if((!logical&&strcmp(name,"partition-size"))||!valid_name(arg,slot))return invalid;
		if(has_slot){
			snprintf(suffixed,sizeof(suffixed),"%s_%c",arg,slot);
			arg=suffixed;
		}
		req.action=LP_GET_SIZE;
		req.name=arg;
		req.result_bytes=&bytes;
		int rc=android_super(fd,&req);
		if(logical&&rc==ENOENT)return "OKAYno";
		if(rc)return failed;
		if(logical)return "OKAYyes";
		snprintf(result,64,"OKAY0x%llx",(unsigned long long)bytes);
		return result;
	}
	if(!valid_name(name,slot))return invalid;
	req.name=name;
	if(!strcmp(op,"create-logical-partition"))req.action=LP_ADD;
	else if(!strcmp(op,"resize-logical-partition"))req.action=LP_RESIZE;
	else if(!strcmp(op,"delete-logical-partition"))req.action=LP_REMOVE;
	else return invalid;
	if(req.action==LP_REMOVE?arg!=NULL:(!arg||!parse_size(arg,&req.bytes)))return invalid;
	if(!writable)return "FAILread-only session";
	return android_super(fd,&req)?failed:"OKAY";
}

static int session(int fd,char slot,bool writable){
	unsigned char hdr[8];
	static char cmd[COMMAND_MAX+1];
	char result[64];
	if(transfer(1,"FB01",4,true)!=1||transfer(0,hdr,4,false)!=1||
	   memcmp(hdr,"FB",2)||!digit(hdr[2])||!digit(hdr[3])||(hdr[2]=='0'&&hdr[3]=='0'))return 1;
	for(;;){
		int rc=transfer(0,hdr,sizeof(hdr),false);
		if(!rc)return 0;
		if(rc<0)return 1;
		uint64_t len=0;
		for(size_t i=0;i<sizeof(hdr);i++)len=len<<8|hdr[i];
		if(!len||len>COMMAND_MAX||transfer(0,cmd,(size_t)len,false)!=1)return 1;
		cmd[len]=0;
		const char*reply="FAILinvalid command";
		size_t i=0;
		while(i<len&&cmd[i]>=0x20&&(unsigned char)cmd[i]<=0x7e)i++;
		if(i==len)reply=command(fd,slot,writable,cmd,result);
		size_t n=strlen(reply);
		memset(hdr,0,sizeof(hdr));
		hdr[7]=(unsigned char)n;
		if(transfer(1,hdr,sizeof(hdr),true)!=1||transfer(1,(void*)reply,n,true)!=1)return 1;
	}
}

int main(int argc,char**argv){
	struct stat st;
	bool writable=argc==4&&!strcmp(argv[3],"--write");
	if((argc!=3&&!writable)||(strcmp(argv[2],"_a")&&strcmp(argv[2],"_b"))){
		fprintf(stderr,"usage: fastbootd IMAGE _a|_b [--write]\n");
		return 2;
	}
	if(geteuid()||signal(SIGPIPE,SIG_IGN)==SIG_ERR)return 1;
	if(lstat(argv[1],&st)<0||!S_ISREG(st.st_mode)){
		fprintf(stderr,"fastbootd: expected an offline regular super image\n");
		return 1;
	}
	int fd=open(argv[1],(writable?O_RDWR:O_RDONLY)|O_NOFOLLOW|O_NONBLOCK);
	if(fd<0){perror("fastbootd: open image");return 1;}
	int rc=1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode))
		fprintf(stderr,"fastbootd: expected an offline regular super image\n");
	else if(mkdir(SESSION_LOCK,0700)<0)perror("fastbootd: acquire session lock");
	else{
		rc=session(fd,argv[2][1],writable);
		if(rmdir(SESSION_LOCK)<0){perror("fastbootd: release session lock");rc=1;}
	}
	close(fd);
	return rc;
}
