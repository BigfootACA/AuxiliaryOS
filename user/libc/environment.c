/* Process environment lookup and secure temporary-file creation. */
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<fcntl.h>
#include<errno.h>
#include<sys/stat.h>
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

/*
 * The environment array once it has been changed: environ starts out as
 * what exec handed over, and is copied to the heap the first time it
 * grows. Strings replaced are not freed, as a caller of getenv may still
 * hold them.
 */
static char**owned_environ;

static size_t env_count(void){
	size_t n=0;
	while(environ&&environ[n])n++;
	return n;
}

// the index of name's entry, or the count when there is none
static size_t env_find(const char*name,size_t length){
	size_t i;
	for(i=0;environ&&environ[i];i++)
		if(!strncmp(environ[i],name,length)&&environ[i][length]=='=')break;
	return i;
}

// room for one more entry
static int env_grow(void){
	size_t n=env_count();
	char**fresh=malloc((n+2)*sizeof(*fresh));
	if(!fresh){
		errno=ENOMEM;
		return -1;
	}
	if(n)memcpy(fresh,environ,n*sizeof(*fresh));
	fresh[n]=NULL;
	free(owned_environ);
	environ=owned_environ=fresh;
	return 0;
}

static bool env_name_ok(const char*name){
	return name&&*name&&!strchr(name,'=');
}

int putenv(char*string){
	char*eq=string?strchr(string,'='):NULL;
	size_t i;
	if(!eq||eq==string){
		errno=EINVAL;
		return -1;
	}
	i=env_find(string,(size_t)(eq-string));
	if(!environ||!environ[i]){
		if(env_grow()<0)return -1;
		environ[i+1]=NULL;
	}
	environ[i]=string;
	return 0;
}

int setenv(const char*name,const char*value,int overwrite){
	size_t length,vlength;
	char*entry;
	if(!env_name_ok(name)){
		errno=EINVAL;
		return -1;
	}
	length=strlen(name);
	if(!overwrite&&getenv(name))return 0;
	vlength=strlen(value?:"");
	if(!(entry=malloc(length+vlength+2))){
		errno=ENOMEM;
		return -1;
	}
	memcpy(entry,name,length);
	entry[length]='=';
	memcpy(entry+length+1,value?:"",vlength+1);
	if(putenv(entry)<0){
		free(entry);
		return -1;
	}
	return 0;
}

int unsetenv(const char*name){
	size_t length,i,j;
	if(!env_name_ok(name)){
		errno=EINVAL;
		return -1;
	}
	length=strlen(name);
	// every entry of that name, there may be more than one
	for(i=j=0;environ&&environ[i];i++)
		if(strncmp(environ[i],name,length)||environ[i][length]!='=')environ[j++]=environ[i];
	if(environ)environ[j]=NULL;
	return 0;
}

int clearenv(void){
	free(owned_environ);
	owned_environ=NULL;
	environ=NULL;
	return 0;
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

char*mkdtemp(char*template){
	static volatile uint64_t fallback_counter;
	static const char alphabet[]=
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	size_t length,index;
	uint64_t random;
	int attempt;
	if(!template){errno=EINVAL;return NULL;}
	length=strlen(template);
	if(length<6||memcmp(template+length-6,"XXXXXX",6)){
		errno=EINVAL;return NULL;
	}
	for(attempt=0;attempt<128;attempt++){
		if(getentropy(&random,sizeof(random))<0)
			random=__atomic_add_fetch(
				&fallback_counter,UINT64_C(0x9e3779b97f4a7c15),__ATOMIC_RELAXED
			)^(uint64_t)(uintptr_t)template^(uint64_t)getpid();
		for(index=0;index<6;index++){
			template[length-6+index]=alphabet[random%(sizeof(alphabet)-1)];
			random/=sizeof(alphabet)-1;
		}
		if(!mkdir(template,0700))return template;
		if(errno!=EEXIST)return NULL;
	}
	memcpy(template+length-6,"XXXXXX",6);
	errno=EEXIST;
	return NULL;
}
