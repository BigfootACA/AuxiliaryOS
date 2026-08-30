/* Process environment lookup and secure temporary-file creation. */
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<fcntl.h>
#include<errno.h>
#include<sys/random.h>

extern char**environ;

char*getenv(const char*name){
	size_t length,index;
	if(!name||!*name||strchr(name,'='))return NULL;
	length=strlen(name);
	for(index=0;environ&&environ[index];index++)
		if(!strncmp(environ[index],name,length)&&environ[index][length]=='=')
			return environ[index]+length+1;
	return NULL;
}

int mkostemp(char*template,int flags){
	static volatile uint64_t fallback_counter;
	static const char alphabet[]=
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	size_t length,index;
	uint64_t random;
	int fd,attempt;
	if(!template){errno=EINVAL;return -1;}
	length=strlen(template);
	if(length<6||memcmp(template+length-6,"XXXXXX",6)){
		errno=EINVAL;return -1;
	}
	if(flags&~(O_APPEND|O_CLOEXEC|O_SYNC)){errno=EINVAL;return -1;}
	for(attempt=0;attempt<128;attempt++){
		if(getentropy(&random,sizeof(random))<0)
			random=__atomic_add_fetch(
				&fallback_counter,UINT64_C(0x9e3779b97f4a7c15),__ATOMIC_RELAXED
			)^(uint64_t)(uintptr_t)template^(uint64_t)getpid();
		for(index=0;index<6;index++){
			template[length-6+index]=alphabet[random%(sizeof(alphabet)-1)];
			random/=sizeof(alphabet)-1;
		}
		fd=open(template,O_RDWR|O_CREAT|O_EXCL|flags,0600);
		if(fd>=0)return fd;
		if(errno!=EEXIST)return -1;
	}
	memcpy(template+length-6,"XXXXXX",6);
	errno=EEXIST;
	return -1;
}

int mkstemp(char*template){ return mkostemp(template,0); }
