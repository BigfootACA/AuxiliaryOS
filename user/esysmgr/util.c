/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What the manager needs and libc does not have: string vectors, shell
 * style splitting, folders, users and groups from /etc, signal names.
 */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include"esysmgr.h"

void strv_free(char**v){
	if(!v)return;
	for(char**p=v;*p;p++)free(*p);
	free(v);
}

size_t strv_len(char*const*v){
	size_t n=0;
	while(v&&v[n])n++;
	return n;
}

// v with s appended; v is consumed, NULL when out of memory
char**strv_add(char**v,const char*s){
	size_t n=strv_len(v);
	char**grown;
	char*copy=strdup(s);
	if(!copy||!(grown=realloc(v,(n+2)*sizeof(*grown)))){
		free(copy);
		strv_free(v);
		return NULL;
	}
	grown[n]=copy;
	grown[n+1]=NULL;
	return grown;
}

// v with key=value appended, however long; v is consumed, NULL when out of memory
char**strv_add_pair(char**v,const char*key,const char*value){
	char*entry;
	if(asprintf(&entry,"%s=%s",key,value)<0){
		strv_free(v);
		return NULL;
	}
	v=strv_add(v,entry);
	free(entry);
	return v;
}

bool strv_has(char*const*v,const char*s){
	for(size_t i=0;v&&v[i];i++)if(!strcmp(v[i],s))return true;
	return false;
}

char**split_command(const char*text){
	char**v=calloc(1,sizeof(*v));
	char*word=malloc(strlen(text)+1);
	size_t n=0;
	bool in_word=false;
	char quote=0;
	if(!v||!word){
		free(v);
		free(word);
		return NULL;
	}
	for(const char*p=text;;p++){
		char c=*p;
		if(!c||(!quote&&(c==' '||c=='\t'||c=='\n'))){
			if(quote){
				// an unterminated quote
				strv_free(v);
				v=NULL;
				break;
			}
			if(in_word){
				word[n]=0;
				if(!(v=strv_add(v,word)))break;
				n=0;
				in_word=false;
			}
			if(!c)break;
			continue;
		}
		in_word=true;
		if(quote=='\''){
			if(c=='\'')quote=0;
			else word[n++]=c;
		}else if(c=='\\'&&p[1]&&(!quote||p[1]=='"'||p[1]=='\\'||p[1]=='$'))word[n++]=*++p;
		else if(quote=='"'&&c=='"')quote=0;
		else if(!quote&&(c=='\''||c=='"'))quote=c;
		else word[n++]=c;
	}
	free(word);
	if(v&&!v[0]){
		strv_free(v);
		v=NULL;
	}
	return v;
}

int mkdir_p(const char*path,mode_t mode){
	char buf[1024];
	size_t len=strlen(path);
	if(len>=sizeof(buf))return ENAMETOOLONG;
	memcpy(buf,path,len+1);
	for(char*p=buf+1;;p++){
		if(*p!='/'&&*p)continue;
		char saved=*p;
		*p=0;
		// a read-only parent such as /sys/fs refuses with EROFS even when it is there
		if(mkdir(buf,mode)<0&&errno!=EEXIST){
			int e=errno;
			struct stat st;
			if(stat(buf,&st)<0||!S_ISDIR(st.st_mode))return e;
		}
		if(!saved)break;
		*p=saved;
	}
	return 0;
}

char*mount_field(char**at){
	char*start=*at,*in=start,*out=start;
	while(*in&&*in!=' '){
		if(in[0]=='\\'&&in[1]>='0'&&in[1]<='3'&&in[2]>='0'&&in[2]<='7'&&in[3]>='0'&&in[3]<='7'){
			*out++=(char)((in[1]-'0')*64+(in[2]-'0')*8+(in[3]-'0'));
			in+=4;
		}else *out++=*in++;
	}
	if(*in)in++;
	*out=0;
	*at=in;
	return start;
}

bool mounted_at(const char*path,char*source,size_t slen,char*fstype,size_t flen){
	char*text=read_text("/proc/self/mounts",NULL),*line,*save=NULL;
	bool found=false;
	// the last one listed there is the one on top, which is what is seen there
	for(line=text?strtok_r(text,"\n",&save):NULL;line;line=strtok_r(NULL,"\n",&save)){
		char*src=mount_field(&line),*target=mount_field(&line),*type=mount_field(&line);
		if(strcmp(target,path))continue;
		found=true;
		if(source)snprintf(source,slen,"%s",src);
		if(fstype)snprintf(fstype,flen,"%s",type);
	}
	free(text);
	return found;
}

// all of fd, which it closes, up to max bytes: EFBIG past that
static char*read_all(int fd,size_t*len,size_t max){
	size_t cap=4096,used=0;
	char*buf=NULL;
	int e=0;
	for(;;){
		ssize_t n;
		char*grown;
		if(used+1>=cap||!buf){
			if(buf)cap*=2;
			if(!(grown=realloc(buf,cap))){
				e=ENOMEM;
				break;
			}
			buf=grown;
		}
		n=read(fd,buf+used,cap-used-1);
		if(n<0&&errno==EINTR)continue;
		if(n<0){
			e=errno;
			break;
		}
		if(!n)break;
		if((used+=(size_t)n)>max){
			e=EFBIG;
			break;
		}
	}
	close(fd);
	if(e){
		free(buf);
		errno=e;
		return NULL;
	}
	buf[used]=0;
	if(len)*len=used;
	return buf;
}

char*read_text(const char*path,size_t*len){
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	return fd<0?NULL:read_all(fd,len,(size_t)-1);
}

// as large as a unit file, or a list of them, may be
#define CONFIG_MAX (4u<<20)

char*read_config(const char*path,size_t*len){
	struct stat st;
	int fd,e=0;
	/*
	 * Not waiting at the open, as for a FIFO with no writer, and only a
	 * file, as one that is a link to /dev/zero would be read for good; read
	 * through what was looked at, not whatever the path names by then.
	 */
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY))<0)return NULL;
	if(fstat(fd,&st)<0)e=errno;
	else if(!S_ISREG(st.st_mode))e=EINVAL;
	if(e){
		close(fd);
		errno=e;
		return NULL;
	}
	return read_all(fd,len,CONFIG_MAX);
}

int write_text(const char*path,const char*text){
	size_t len=strlen(text);
	int fd=open(path,O_WRONLY|O_CLOEXEC),r=0;
	if(fd<0)return errno;
	if(write(fd,text,len)!=(ssize_t)len)r=errno?:EIO;
	close(fd);
	return r;
}

struct linux_dirent64{
	unsigned long long ino;
	long long off;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

_Static_assert(offsetof(struct linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

static int compare_names(const void*a,const void*b){
	return strcmp(*(char*const*)a,*(char*const*)b);
}

char**list_dir(const char*path){
	char buf[2048];
	char**v;
	size_t count=0,cap=16;
	ssize_t n=0;
	int fd, e=0;
	errno=0;
	fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return NULL;
	if(!(v=calloc(cap+1,sizeof(*v)))){
		close(fd);
		errno=ENOMEM;
		return NULL;
	}
	// names added with room made twice as large each time
	while(!e&&(n=getdents64(fd,buf,sizeof(buf)))>0)for(ssize_t off=0;off<n&&!e;){
		struct linux_dirent64*d=(void*)(buf+off);
		size_t header=offsetof(struct linux_dirent64,name);
		if((size_t)(n-off)<header+1){e=EIO;break;}
		if(d->reclen<header+1||d->reclen>n-off||d->reclen>256+sizeof(*d)+8||
			!memchr(d->name,0,d->reclen-header)){e=EIO;break;}
		off+=d->reclen;
		if(!d->name[0]||!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
		if(count==cap){
			char**grown=realloc(v,(cap*2+1)*sizeof(*v));
			if(!grown){
				e=ENOMEM;
				break;
			}
			v=grown;
			cap*=2;
		}
		if(!(v[count]=strdup(d->name)))e=ENOMEM;
		else v[++count]=NULL;
	}
	// a folder that could not be read to its end is no folder of fewer names
	if(!e&&n<0)e=errno;
	close(fd);
	if(e){
		strv_free(v);
		errno=e;
		return NULL;
	}
	qsort(v,count,sizeof(*v),compare_names);
	return v;
}

uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

/*
 * Every line of an /etc/passwd style file split at its colons, fields
 * pointing into line, which is changed: false at the end.
 */
static bool next_entry(char**at,char**fields,size_t want){
	char*line,*end;
	for(;;){
		size_t n=0;
		if(!*at||!**at)return false;
		line=*at;
		if((end=strchr(line,'\n'))){
			*end=0;
			*at=end+1;
		}else *at=line+strlen(line);
		fields[n++]=line;
		for(char*p=line;*p&&n<want;p++)if(*p==':'){
			*p=0;
			fields[n++]=p+1;
		}
		if(n==want&&*line&&*line!='#')return true;
	}
}

/*
 * A decimal id, as an id has to be: digits only, and below the all-ones
 * value, which set*id takes for "leave it be", so -1 never quietly means
 * staying root.
 */
static bool number(const char*s,unsigned long*out){
	char*end;
	if(*s<'0'||*s>'9')return false;
	errno=0;
	*out=strtoul(s,&end,10);
	return !*end&&!errno&&*out<0xFFFFFFFFUL;
}

int lookup_user(const char*name,uid_t*uid,gid_t*gid,char**home){
	char*text=read_text("/etc/passwd",NULL),*at=text,*f[7];
	unsigned long id,u,g;
	bool by_number=number(name,&id);
	int r=ENOENT;
	// what looks like an id but is none is wrong, not a name
	if(!by_number&&((*name>='0'&&*name<='9')||*name=='-'))return EINVAL;
	while(text&&next_entry(&at,f,7)){
		// an entry with ids that are none is no one's
		if(!number(f[2],&u)||!number(f[3],&g))continue;
		if(by_number?u!=id:strcmp(f[0],name))continue;
		*uid=(uid_t)u;
		if(gid)*gid=(gid_t)g;
		if(home)*home=strdup(f[5]);
		r=0;
		break;
	}
	free(text);
	// a number nobody is named is still a user
	if(r&&by_number){
		*uid=(uid_t)id;
		if(gid)*gid=(gid_t)id;
		if(home)*home=strdup("/");
		r=0;
	}
	return r;
}

int lookup_group(const char*name,gid_t*gid){
	char*text=read_text("/etc/group",NULL),*at=text,*f[4];
	unsigned long id;
	int r=ENOENT;
	if(number(name,&id)){
		free(text);
		*gid=(gid_t)id;
		return 0;
	}
	if((*name>='0'&&*name<='9')||*name=='-'){
		free(text);
		return EINVAL;
	}
	while(text&&next_entry(&at,f,4)){
		if(strcmp(f[0],name)||!number(f[2],&id))continue;
		*gid=(gid_t)id;
		r=0;
		break;
	}
	free(text);
	return r;
}

// the name of the user with id, for one given by number, NULL for nobody
static char*name_of_uid(unsigned long id){
	char*text=read_text("/etc/passwd",NULL),*at=text,*f[7],*name=NULL;
	unsigned long u;
	while(text&&!name&&next_entry(&at,f,7))if(number(f[2],&u)&&u==id)name=strdup(f[0]);
	free(text);
	return name;
}

int user_groups(const char*user,gid_t primary,gid_t*groups,size_t cap,size_t*count){
	char*text,*at,*f[4],*named=NULL;
	unsigned long id;
	size_t n=0;
	if(cap)groups[n++]=primary;
	// group members are listed by name
	if(number(user,&id)){
		if(!(named=name_of_uid(id))){
			*count=n;
			return 0;
		}
		user=named;
	}
	at=text=read_text("/etc/group",NULL);
	while(text&&next_entry(&at,f,4)){
		unsigned long g;
		if(!number(f[2],&g))continue;
		// members are a comma separated list
		for(char*m=f[3],*comma;m&&*m;m=comma?comma+1:NULL){
			if((comma=strchr(m,',')))*comma=0;
			if(!strcmp(m,user)&&(gid_t)g!=primary&&n<cap)groups[n++]=(gid_t)g;
		}
	}
	free(text);
	free(named);
	*count=n;
	return 0;
}

static const char*const signal_names[]={
	[SIGHUP]="HUP",[SIGINT]="INT",[SIGQUIT]="QUIT",[SIGILL]="ILL",[SIGTRAP]="TRAP",
	[SIGABRT]="ABRT",[SIGBUS]="BUS",[SIGFPE]="FPE",[SIGKILL]="KILL",[SIGUSR1]="USR1",
	[SIGSEGV]="SEGV",[SIGUSR2]="USR2",[SIGPIPE]="PIPE",[SIGALRM]="ALRM",[SIGTERM]="TERM",
	[SIGSTKFLT]="STKFLT",[SIGCHLD]="CHLD",[SIGCONT]="CONT",[SIGSTOP]="STOP",[SIGTSTP]="TSTP",
	[SIGTTIN]="TTIN",[SIGTTOU]="TTOU",[SIGURG]="URG",[SIGXCPU]="XCPU",[SIGXFSZ]="XFSZ",
	[SIGVTALRM]="VTALRM",[SIGPROF]="PROF",[SIGWINCH]="WINCH",[SIGIO]="IO",[SIGPWR]="PWR",
	[SIGSYS]="SYS",
};

int signal_number(const char*name){
	unsigned long n;
	if(number(name,&n))return n>0&&n<=64?(int)n:-1;
	if(!strncmp(name,"SIG",3))name+=3;
	for(int i=1;i<(int)(sizeof(signal_names)/sizeof(*signal_names));i++)
		if(signal_names[i]&&!strcmp(signal_names[i],name))return i;
	return -1;
}

const char*signal_name(int sig){
	if(sig>0&&sig<(int)(sizeof(signal_names)/sizeof(*signal_names))&&signal_names[sig])return signal_names[sig];
	return "?";
}
