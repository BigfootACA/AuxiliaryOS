/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * toolbox: small POSIX command implementations in one static executable.
 */

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<signal.h>
#include<sys/stat.h>
#include<sys/utsname.h>
#include<syscall.h>

typedef int(*applet_fn)(int,char**);
typedef struct applet{ const char*name;applet_fn fn; }applet;
extern char**environ;

static int eprintf(const char*fmt,...){
	va_list va;char*s=NULL;int n;
	va_start(va,fmt);n=(int)vasprintf(&s,fmt,va);va_end(va);
	if(s){ write(2,s,(size_t)n);free(s); }
	return n;
}

static const char*base_name(const char*p){
	const char*s=strrchr(p,'/');
	return s?s+1:p;
}

static int copy_fd(int in,int out){
	char buf[2048];ssize_t n,off;
	while((n=read(in,buf,sizeof(buf)))>0){
		for(off=0;off<n;){
			ssize_t w=write(out,buf+off,(size_t)(n-off));
			if(w<0)return -1;
			off+=w;
		}
	}
	return n<0?-1:0;
}

static int cat_main(int argc,char**argv){
	int i=1,fd,ret=0;
	if(argc==1)return copy_fd(0,1)<0?1:0;
	for(;i<argc;i++){
		fd=!strcmp(argv[i],"-")?0:open(argv[i],O_RDONLY);
		if(fd<0){ eprintf("cat: %s: %s\n",argv[i],strerror(errno));ret=1;continue; }
		if(copy_fd(fd,1)<0){ eprintf("cat: %s: %s\n",argv[i],strerror(errno));ret=1; }
		if(fd!=0)close(fd);
	}
	return ret;
}

static int echo_main(int argc,char**argv){
	int i=1,nl=1,first=1;
	if(i<argc&&!strcmp(argv[i],"-n"))nl=0,i++;
	for(;i<argc;i++){ if(!first)write(1," ",1);write(1,argv[i],strlen(argv[i]));first=0; }
	if(nl)write(1,"\n",1);
	return 0;
}

static void print_escaped(const char*s){
	for(;*s;s++){
		if(*s=='\\'&&s[1]){
			s++;
			switch(*s){case 'n':putchar('\n');break;case 'r':putchar('\r');break;
			case 't':putchar('\t');break;case 'b':putchar('\b');break;
			case '\\':putchar('\\');break;default:putchar(*s);break;}
		}else putchar(*s);
	}
}

static int printf_main(int argc,char**argv){
	int i;
	if(argc<2)return 0;
	/* Small but useful: expand escapes and substitute each %s in order. */
	const char*f=argv[1];i=2;
	while(*f){
		if(f[0]=='%'&&f[1]=='s'){ if(i<argc)print_escaped(argv[i++]);f+=2;continue; }
		if(f[0]=='%'&&f[1]=='%'){ putchar('%');f+=2;continue; }
		if(f[0]=='\\'&&f[1]){ char t[3]={f[0],f[1],0};print_escaped(t);f+=2;continue; }
		putchar(*f++);
	}
	return 0;
}

static int pwd_main(int argc,char**argv){
	char path[2048];(void)argc;(void)argv;
	if(!getcwd(path,sizeof(path))){ eprintf("pwd: %s\n",strerror(errno));return 1; }
	puts(path);return 0;
}

struct linux_dirent64{ uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[]; };

static char type_char(mode_t mode){
	if(S_ISDIR(mode))return 'd';
	if(S_ISLNK(mode))return 'l';
	if(S_ISCHR(mode))return 'c';
	if(S_ISBLK(mode))return 'b';
	return '-';
}

static int list_one(const char*path,bool detail){
	int fd=open(path,O_RDONLY|O_DIRECTORY),ret=0;char buf[1024],full[2048];ssize_t n;struct stat st;
	if(fd<0){
		if(stat(path,&st)<0){ eprintf("ls: %s: %s\n",path,strerror(errno));return 1; }
		if(detail)printf("%c%03o %8lld ",type_char(st.st_mode),st.st_mode&0777,st.st_size);
		puts(path);return 0;
	}
	while((n=getdents64(fd,buf,sizeof(buf)))>0){
		ssize_t off=0;
		while(off<n){
			struct linux_dirent64*d=(void*)(buf+off);
			if(detail){
				snprintf(full,sizeof(full),!strcmp(path,"/")?"/%s":"%s/%s",path,d->name);
				if(stat(full,&st)==0)printf("%c%03o %8lld ",type_char(st.st_mode),st.st_mode&0777,st.st_size);
			}
			puts(d->name);off+=d->reclen;
		}
	}
	if(n<0){eprintf("ls: %s: %s\n",path,strerror(errno));ret=1;}
	close(fd);return ret;
}

static int ls_main(int argc,char**argv){
	bool detail=false;int i=1,ret=0;
	if(i<argc&&!strcmp(argv[i],"-l"))detail=true,i++;
	if(i==argc)return list_one(".",detail);
	for(;i<argc;i++){ if(argc-i>1)printf("%s:\n",argv[i]);ret|=list_one(argv[i],detail); }
	return ret;
}

static int mkdir_p(const char*path,mode_t mode){
	char tmp[2048],*p;
	strlcpy(tmp,path,sizeof(tmp));
	for(p=tmp+1;*p;p++)if(*p=='/'){*p=0;if(mkdir(tmp,mode)<0&&errno!=EEXIST)return -1;*p='/';}
	return mkdir(tmp,mode)<0&&errno!=EEXIST?-1:0;
}
static int mkdir_main(int argc,char**argv){ bool p=false;int i=1,r=0;if(i<argc&&!strcmp(argv[i],"-p"))p=true,i++;for(;i<argc;i++)if((p?mkdir_p(argv[i],0777):mkdir(argv[i],0777))<0){eprintf("mkdir: %s: %s\n",argv[i],strerror(errno));r=1;}return r; }
static int rmdir_main(int argc,char**argv){int i,r=0;for(i=1;i<argc;i++)if(rmdir(argv[i])<0){eprintf("rmdir: %s: %s\n",argv[i],strerror(errno));r=1;}return r;}

static int rm_path(const char*path,bool recursive){
	struct stat st;
	if(lstat(path,&st)<0)return -1;
	if(S_ISDIR(st.st_mode)){
		char buf[1024],*full;ssize_t n,off;int fd;
		if(!recursive){errno=EISDIR;return -1;}
		if((fd=open(path,O_RDONLY|O_DIRECTORY))<0)return -1;
		if(!(full=malloc(2048))){close(fd);errno=ENOMEM;return -1;}
		while((n=getdents64(fd,buf,sizeof(buf)))>0)for(off=0;off<n;){
			struct linux_dirent64*d=(void*)(buf+off);
			snprintf(full,2048,!strcmp(path,"/")?"/%s":"%s/%s",path,d->name);
			if(rm_path(full,true)<0){free(full);close(fd);return -1;}off+=d->reclen;
		}
		free(full);close(fd);return rmdir(path);
	}
	return unlink(path);
}
static int rm_main(int argc,char**argv){bool rec=false,force=false;int i=1,r=0;for(;i<argc&&argv[i][0]=='-';i++){if(strchr(argv[i],'r')||strchr(argv[i],'R'))rec=true;if(strchr(argv[i],'f'))force=true;}for(;i<argc;i++)if(rm_path(argv[i],rec)<0&&!force){eprintf("rm: %s: %s\n",argv[i],strerror(errno));r=1;}return r;}

static int cp_file(const char*src,const char*dst){
	int in=open(src,O_RDONLY),out;
	if(in<0)return -1;
	out=open(dst,O_WRONLY|O_CREAT|O_TRUNC,0666);
	if(out<0){close(in);return -1;}
	int r=copy_fd(in,out);close(in);close(out);return r;
}
static int cp_main(int argc,char**argv){if(argc!=3){eprintf("usage: cp SOURCE DEST\n");return 1;}if(cp_file(argv[1],argv[2])<0){eprintf("cp: %s\n",strerror(errno));return 1;}return 0;}
static int mv_main(int argc,char**argv){if(argc!=3){eprintf("usage: mv SOURCE DEST\n");return 1;}if(rename(argv[1],argv[2])==0)return 0;if(cp_file(argv[1],argv[2])==0&&unlink(argv[1])==0)return 0;eprintf("mv: %s\n",strerror(errno));return 1;}
static int touch_main(int argc,char**argv){int i,fd,r=0;for(i=1;i<argc;i++){fd=open(argv[i],O_WRONLY|O_CREAT,0666);if(fd<0){eprintf("touch: %s: %s\n",argv[i],strerror(errno));r=1;}else close(fd);}return r;}

static int ln_main(int argc,char**argv){bool sym=false;int i=1;if(i<argc&&!strcmp(argv[i],"-s"))sym=true,i++;if(argc-i!=2){eprintf("usage: ln -s TARGET LINK\n");return 1;}if(!sym){eprintf("ln: hard links are not supported\n");return 1;}if(symlink(argv[i],argv[i+1])<0){eprintf("ln: %s\n",strerror(errno));return 1;}return 0;}
static int readlink_main(int argc,char**argv){char b[2048];ssize_t n;if(argc!=2)return 1;if((n=readlink(argv[1],b,sizeof(b)))<0){eprintf("readlink: %s\n",strerror(errno));return 1;}write(1,b,(size_t)n);write(1,"\n",1);return 0;}
static int stat_main(int argc,char**argv){int i,r=0;struct stat st;for(i=1;i<argc;i++){if(lstat(argv[i],&st)<0){eprintf("stat: %s: %s\n",argv[i],strerror(errno));r=1;continue;}printf("  File: %s\n  Size: %lld\tMode: %c%04o\tDevice: %u,%u\n",argv[i],st.st_size,type_char(st.st_mode),st.st_mode&07777,major(st.st_rdev),minor(st.st_rdev));}return r;}

static char*read_all(const char*path,size_t*len){
	int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);char*buf=NULL,*n;size_t cap=0,used=0;ssize_t got;
	if(fd<0)return NULL;
	while(1){if(used+4096+1>cap){cap=cap?cap*2:4096;if(!(n=realloc(buf,cap))){free(buf);buf=NULL;break;}buf=n;}got=read(fd,buf+used,cap-used-1);if(got<=0)break;used+=(size_t)got;}
	if(fd)close(fd);
	if(!buf)return NULL;
	buf[used]=0;if(len)*len=used;return buf;
}
static int head_main(int argc,char**argv){int lines=10,i=1,count=0;char*buf,*p;size_t len;if(i+1<argc&&!strcmp(argv[i],"-n"))lines=atoi(argv[i+1]),i+=2;if(lines<=0)return 0;buf=read_all(i<argc?argv[i]:NULL,&len);if(!buf)return 1;for(p=buf;(size_t)(p-buf)<len;p++){write(1,p,1);if(*p=='\n'&&++count>=lines)break;}free(buf);return 0;}
static int tail_main(int argc,char**argv){int lines=10,i=1,count=0;char*buf,*p,*start;size_t len;if(i+1<argc&&!strcmp(argv[i],"-n"))lines=atoi(argv[i+1]),i+=2;buf=read_all(i<argc?argv[i]:NULL,&len);if(!buf)return 1;start=buf+len;for(p=buf+len;p>buf;p--)if(p[-1]=='\n'&&p<buf+len&&++count>=lines){start=p;break;}if(count<lines)start=buf;write(1,start,(size_t)(buf+len-start));free(buf);return 0;}
static int wc_main(int argc,char**argv){char*buf;size_t len,i,lines=0,words=0;bool in=false;buf=read_all(argc>1?argv[1]:NULL,&len);if(!buf)return 1;for(i=0;i<len;i++){if(buf[i]=='\n')lines++;if(buf[i]==' '||buf[i]=='\n'||buf[i]=='\t')in=false;else if(!in)words++,in=true;}printf("%zu %zu %zu",lines,words,len);if(argc>1)printf(" %s",argv[1]);putchar('\n');free(buf);return 0;}
static int grep_main(int argc,char**argv){bool inv=false,num=false;int i=1,found=0;char*buf,*p,*line;size_t len,ln=1;if(i<argc&&!strcmp(argv[i],"-v"))inv=true,i++;if(i<argc&&!strcmp(argv[i],"-n"))num=true,i++;if(i>=argc)return 2;const char*pat=argv[i++];buf=read_all(i<argc?argv[i]:NULL,&len);if(!buf)return 2;line=buf;for(p=buf;p<=buf+len;p++)if(p==buf+len||*p=='\n'){char save=*p;*p=0;bool hit=strstr(line,pat)!=NULL;if(hit!=inv){if(num)printf("%zu:",ln);write(1,line,strlen(line));write(1,"\n",1);found=1;}*p=save;line=p+1;ln++;}free(buf);return found?0:1;}

static int sleep_main(int argc,char**argv){unsigned left;if(argc!=2)return 1;for(left=(unsigned)atoi(argv[1]);left;)left=sleep(left);return 0;}
static int signal_number(const char*s){static const struct{const char*name;int sig;}names[]={{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},{"KILL",SIGKILL},{"TERM",SIGTERM},{"STOP",SIGSTOP},{"CONT",SIGCONT},{"TSTP",SIGTSTP}};size_t i;if(*s>='0'&&*s<='9')return atoi(s);if(!strncmp(s,"SIG",3))s+=3;for(i=0;i<sizeof(names)/sizeof(names[0]);i++)if(!strcmp(s,names[i].name))return names[i].sig;return -1;}
static int kill_main(int argc,char**argv){int sig=SIGTERM,i=1,r=0;if(i<argc&&argv[i][0]=='-'){sig=signal_number(argv[i++]+1);if(sig<0){eprintf("kill: unknown signal\n");return 1;}}for(;i<argc;i++)if(kill((pid_t)atoll(argv[i]),sig)<0){eprintf("kill: %s: %s\n",argv[i],strerror(errno));r=1;}return r;}

static int test_main(int argc,char**argv){
	int n=argc-1,off=1;bool r=false;struct stat st;
	if(!strcmp(base_name(argv[0]),"[")){if(n<1||strcmp(argv[argc-1],"]")){eprintf("[: missing ]\n");return 2;}n--;}
	if(n==0)return 1;
	if(n==1)return argv[off][0]?0:1;
	if(n==2){if(!strcmp(argv[off],"!"))return argv[off+1][0]?1:0;if(!strcmp(argv[off],"-n"))r=argv[off+1][0]!=0;else if(!strcmp(argv[off],"-z"))r=argv[off+1][0]==0;else if(!strcmp(argv[off],"-e"))r=stat(argv[off+1],&st)==0;else if(!strcmp(argv[off],"-d"))r=stat(argv[off+1],&st)==0&&S_ISDIR(st.st_mode);else if(!strcmp(argv[off],"-f"))r=stat(argv[off+1],&st)==0&&S_ISREG(st.st_mode);else return 2;return r?0:1;}
	if(n==3){const char*op=argv[off+1];if(!strcmp(op,"="))r=!strcmp(argv[off],argv[off+2]);else if(!strcmp(op,"!="))r=strcmp(argv[off],argv[off+2])!=0;else if(!strcmp(op,"-eq"))r=atoll(argv[off])==atoll(argv[off+2]);else if(!strcmp(op,"-ne"))r=atoll(argv[off])!=atoll(argv[off+2]);else if(!strcmp(op,"-lt"))r=atoll(argv[off])<atoll(argv[off+2]);else if(!strcmp(op,"-le"))r=atoll(argv[off])<=atoll(argv[off+2]);else if(!strcmp(op,"-gt"))r=atoll(argv[off])>atoll(argv[off+2]);else if(!strcmp(op,"-ge"))r=atoll(argv[off])>=atoll(argv[off+2]);else return 2;return r?0:1;}
	return 2;
}

static int env_main(int argc,char**argv){int i;(void)argc;(void)argv;for(i=0;environ&&environ[i];i++)puts(environ[i]);return 0;}
static int seq_main(int argc,char**argv){long long first=1,step=1,last,i;if(argc==2)last=atoll(argv[1]);else if(argc==3)first=atoll(argv[1]),last=atoll(argv[2]);else if(argc==4)first=atoll(argv[1]),step=atoll(argv[2]),last=atoll(argv[3]);else return 1;if(step==0)return 1;if(step>0)for(i=first;i<=last;i+=step)printf("%lld\n",i);else for(i=first;i>=last;i+=step)printf("%lld\n",i);return 0;}

struct task_info{int64_t pid,ppid,pgid,sid;int32_t state,reserved;char name[32];};
static int ps_main(int argc,char**argv){struct task_info*t;intn_t n;size_t i;(void)argc;(void)argv;if(!(t=malloc(128*sizeof(*t))))return 1;n=syscall(65537,(uintn_t)t,128);if(n<0){free(t);return 1;}puts("  PID  PPID  PGID STAT COMMAND");for(i=0;i<(size_t)n;i++){char st=t[i].state==5?'T':(t[i].state==1?'D':(t[i].state==2?'S':(t[i].state>=6?'Z':'R')));printf("%5lld %5lld %5lld   %c  %s\n",t[i].pid,t[i].ppid,t[i].pgid,st,t[i].name);}free(t);return 0;}
static int uname_main(int argc,char**argv){struct utsname u;if(uname(&u)<0)return 1;if(argc>1&&!strcmp(argv[1],"-a"))printf("%s %s %s %s %s\n",u.sysname,u.nodename,u.release,u.version,u.machine);else puts(u.sysname);return 0;}
static int basename_main(int argc,char**argv){if(argc!=2)return 1;puts(base_name(argv[1]));return 0;}
static int dirname_main(int argc,char**argv){char b[2048],*p;if(argc!=2)return 1;strlcpy(b,argv[1],sizeof(b));p=strrchr(b,'/');if(!p)puts(".");else if(p==b)puts("/");else *p=0,puts(b);return 0;}
static int true_main(int argc,char**argv){(void)argc;(void)argv;return 0;}
static int false_main(int argc,char**argv){(void)argc;(void)argv;return 1;}
static int clear_main(int argc,char**argv){(void)argc;(void)argv;write(1,"\033[H\033[2J",7);return 0;}

static const applet applets[]={
	{"basename",basename_main},{"cat",cat_main},{"clear",clear_main},{"cp",cp_main},
	{"dirname",dirname_main},{"echo",echo_main},{"env",env_main},{"false",false_main},{"grep",grep_main},
	{"head",head_main},{"kill",kill_main},{"ln",ln_main},{"ls",ls_main},
	{"mkdir",mkdir_main},{"mv",mv_main},{"printf",printf_main},{"ps",ps_main},
	{"pwd",pwd_main},{"readlink",readlink_main},{"rm",rm_main},{"rmdir",rmdir_main},
	{"seq",seq_main},{"sleep",sleep_main},{"stat",stat_main},{"tail",tail_main},{"test",test_main},
	{"[",test_main},{"touch",touch_main},{"true",true_main},{"uname",uname_main},{"wc",wc_main},
};

int main(int argc,char**argv){
	const char*name=base_name(argv[0]);size_t i;
	if(!strcmp(name,"toolbox")){
		if(argc<2){eprintf("toolbox: missing applet\n");return 1;}
		name=argv[1],argv++,argc--;
	}
	for(i=0;i<sizeof(applets)/sizeof(applets[0]);i++)
		if(!strcmp(name,applets[i].name))return applets[i].fn(argc,argv);
	eprintf("toolbox: unknown applet '%s'\n",name);
	return 127;
}
