/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Trees that change while something walks them, at points the test picks. */
#include"tree-race.h"
#include<linux/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/uio.h>
#include<sys/wait.h>

int race_run(char*const argv[],int*input,int*errors){
	int in[2]={-1,-1},err[2]={-1,-1},status=0;
	char*envp[]={"PATH=/bin:/sbin","HOME=/",NULL};
	if((input&&pipe(in))||(errors&&pipe(err)))return -1;
	pid_t pid=fork();
	if(!pid){
		if(input){dup2(in[0],0);close(in[0]);close(in[1]);}
		if(errors){dup2(err[1],2);close(err[0]);close(err[1]);}
		execve(argv[0],argv,envp);
		_exit(127);
	}
	if(input){close(in[0]);*input=in[1];}
	if(errors){close(err[1]);*errors=err[0];}
	if(pid<0)return -1;
	if(input||errors)return pid;
	return waitpid(pid,&status,0)==pid&&WIFEXITED(status)?WEXITSTATUS(status):-1;
}

void fill(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(fd<0||write(fd,text,strlen(text))!=(ssize_t)strlen(text))check(false,"write a race fixture");
	if(fd>=0)close(fd);
}

bool holds(const char*path,const char*text){
	char data[32]={0};
	int fd=open(path,O_RDONLY);
	ssize_t length=fd<0?-1:read(fd,data,sizeof(data)-1);
	if(fd>=0)close(fd);
	return length>=0&&!strcmp(data,text);
}

bool absent(const char*path){
	struct stat st;
	return lstat(path,&st)<0&&errno==ENOENT;
}

/* ---- a filesystem that swaps its entries between two requests ---- */

enum{NODE_TOP=2,NODE_MID,NODE_KEEP,NODE_LINK,NODE_FILE,NODE_ADDED,NODE_OTHER};
#define RECREATE_MAX 50U

typedef struct fake{
	int fd;
	scene scene;
	unsigned arm,looks,opened,looked;
	bool made,linked,copied;
	counts count;
}fake;

static void answer(fake*f,uint64_t unique,int error,const void*body,size_t length){
	fuse_out_header header={.len=sizeof(header)+length,.unique=unique,.error=-error};
	struct iovec vec[2]={{.iov_base=&header,.iov_len=sizeof(header)},{.iov_base=(void*)body,.iov_len=length}};
	(void)writev(f->fd,vec,length?2:1);
}

static const char*link_text(const fake*f){
	if(f->scene==LINK_MOVED&&f->looked<f->looks)return INSIDE;
	return f->scene==FILE_LOOKED||f->scene==ABSENT_SWAPPED?VICTIM "/keep":VICTIM;
}

static fuse_attr node_attr(const fake*f,uint64_t node){
	fuse_attr attr={.ino=node,.nlink=1,.blksize=4096};
	switch(node){
		case NODE_LINK:attr.mode=S_IFLNK|0777;attr.size=strlen(link_text(f));break;
		case NODE_KEEP:case NODE_FILE:case NODE_ADDED:attr.mode=S_IFREG|0644;attr.size=6;break;
		default:attr.mode=S_IFDIR|0755;break;
	}
	if(node==NODE_KEEP&&f->scene==CHANGED&&f->opened>=f->arm)attr.mtime=1;
	return attr;
}

/* The names in "mid", which RENEWED changes with every removal. */
static bool keep_name(const fake*f,char name[16]){
	if((f->scene==RECREATED||f->scene==RENEWED)?f->count.unlinks>=RECREATE_MAX:f->count.unlinks>0)return false;
	if(f->scene==RENEWED)snprintf(name,16,"keep%u",f->count.unlinks);
	else strcpy(name,"keep");
	return true;
}

static bool added_there(const fake*f){
	return (f->scene==GROWN||f->scene==READ_FAILS)&&f->opened>=f->arm&&!f->count.added;
}

static uint64_t node_lookup(fake*f,uint64_t parent,const char*name){
	char keep[16];
	if(parent==FUSE_ROOT_ID&&!strcmp(name,"top")){
		bool other=f->scene==TOP_LOOKED?f->looked++>=f->looks:f->scene==TOP_OTHER&&f->copied;
		return other?NODE_OTHER:NODE_TOP;
	}
	if(parent==NODE_OTHER&&(f->scene==TOP_OTHER||f->scene==TOP_LOOKED))return strcmp(name,"other")||f->count.others?0:NODE_FILE;
	if(parent==NODE_OTHER&&f->scene==OTHER_LOOKED)return strcmp(name,"keep")||f->count.others?0:NODE_KEEP;
	if(parent==NODE_MID&&!strcmp(name,"added"))return added_there(f)?NODE_ADDED:0;
	if(parent==NODE_MID)return keep_name(f,keep)&&!strcmp(name,keep)?NODE_KEEP:0;
	if(parent!=NODE_TOP)return 0;
	if(f->scene==ABSENT_SWAPPED)return strcmp(name,"keep")||f->looked++<f->looks?0:NODE_LINK;
	if(strcmp(name,"mid"))return 0;
	switch(f->scene){
		case SWAP_LOOKED:case FILE_LOOKED:
			if(f->opened>=f->arm&&f->looked++>=f->looks)return NODE_LINK;
			return f->scene==FILE_LOOKED?NODE_FILE:NODE_MID;
		case OTHER_LOOKED:return f->opened>=f->arm&&f->looked++>=f->looks?NODE_OTHER:NODE_MID;
		case SWAP_OPENED:return f->linked?NODE_LINK:NODE_MID;
		case MADE_SWAPPED:return f->made?NODE_LINK:0;
		case MADE_OTHER:return f->made?NODE_MID:0;
		case EMPTIED_OTHER:return f->count.rmdirs?0:f->count.unlinks?NODE_OTHER:NODE_MID;
		case LINK_MOVED:return NODE_LINK;
		default:return f->count.rmdirs?0:NODE_MID;
	}
}

static size_t list_add(uint8_t*buffer,size_t at,uint64_t off,const char*name){
	fuse_dirent*entry=(void*)(buffer+at);
	*entry=(fuse_dirent){.ino=NODE_MID,.off=off,.namelen=(uint32_t)strlen(name)};
	memcpy(entry->name,name,entry->namelen);
	return at+FUSE_REC_ALIGN(FUSE_NAME_OFFSET+entry->namelen);
}

static size_t node_list(const fake*f,uint64_t node,uint64_t offset,uint8_t*buffer){
	char name[16];
	size_t length=0;
	if(node==NODE_MID){
		if(offset<1&&keep_name(f,name))length=list_add(buffer,length,1,name);
		if(offset<2&&added_there(f))length=list_add(buffer,length,2,"added");
	}else if(node==NODE_TOP&&!offset&&f->scene!=ABSENT_SWAPPED&&!f->count.rmdirs&&
		((f->scene!=MADE_SWAPPED&&f->scene!=MADE_OTHER)||f->made))length=list_add(buffer,length,1,"mid");
	else if(node==NODE_OTHER&&(f->scene==TOP_OTHER||f->scene==TOP_LOOKED)&&!offset&&!f->count.others)length=list_add(buffer,length,1,"other");
	else if(node==FUSE_ROOT_ID&&!offset)length=list_add(buffer,length,1,"top");
	return length;
}

static void note(fake*f,char event){
	size_t length=strlen(f->count.trace);
	if(f->opened>=f->arm&&length<sizeof(f->count.trace)-1U)f->count.trace[length]=event;
}

static bool serve(fake*f,const fuse_in_header*in){
	const void*body=in+1;
	switch(in->opcode){
		case FUSE_INIT:{
			fuse_init_out out={.major=7,.minor=31,.max_write=4096};
			answer(f,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_GETATTR:{
			fuse_attr_out out={.attr=node_attr(f,in->nodeid)};
			answer(f,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_LOOKUP:{
			uint64_t node=node_lookup(f,in->nodeid,body);
			fuse_entry_out out={.nodeid=node,.generation=1,.attr=node_attr(f,node)};
			if(node==NODE_MID||node==NODE_LINK||node==NODE_OTHER)note(f,node==NODE_MID?'m':node==NODE_LINK?'l':'o');
			if(node)answer(f,in->unique,0,&out,sizeof(out));
			else answer(f,in->unique,ENOENT,NULL,0);
			break;
		}
		case FUSE_MKDIR:{
			fuse_entry_out out={.nodeid=NODE_MID,.generation=1,.attr=node_attr(f,NODE_MID)};
			f->made=true;answer(f,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_READLINK:
			answer(f,in->unique,0,link_text(f),strlen(link_text(f)));
			if(f->scene==LINK_MOVED)f->looked++;
			break;
		case FUSE_OPENDIR:
			if(in->nodeid==NODE_TOP)f->opened++;
			if(in->nodeid==NODE_MID&&f->opened>=f->arm)f->linked=true;
			if(in->nodeid==NODE_MID||in->nodeid==NODE_OTHER)note(f,'O');
			__attribute__((fallthrough));
		case FUSE_OPEN:{
			fuse_open_out out={.fh=1};
			if(in->opcode==FUSE_OPEN&&(((const fuse_open_in*)body)->flags&O_ACCMODE)!=O_RDONLY)f->count.written++;
			answer(f,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_READ:{
			const fuse_read_in*read=body;
			bool data=read->offset==0&&read->size>=6;
			if(f->scene==READ_FAILS&&in->nodeid==NODE_ADDED){
				fill(OUT "/top/foreign","foreign");
				fill(OUT "/top/mid/foreign","foreign");
				answer(f,in->unique,EIO,NULL,0);break;
			}
			f->copied=true;
			answer(f,in->unique,0,"inside",data?6:0);break;
		}
		case FUSE_READDIR:{
			uint8_t buffer[96]={0};
			if(in->nodeid==NODE_MID||in->nodeid==NODE_OTHER)f->count.copied_from=node_attr(f,in->nodeid).ino;
			size_t length=node_list(f,in->nodeid,((const fuse_read_in*)body)->offset,buffer);
			answer(f,in->unique,0,buffer,length);break;
		}
		case FUSE_UNLINK:
			if(in->nodeid==NODE_MID&&!strcmp(body,"added"))f->count.added++;
			else if(in->nodeid==NODE_MID)f->count.unlinks++;
			else if(in->nodeid==NODE_OTHER)f->count.others++;
			f->count.removed_from=node_attr(f,in->nodeid).ino;
			note(f,'U');
			answer(f,in->unique,0,NULL,0);break;
		case FUSE_RMDIR:{
			char name[16];
			if(!strcmp(body,"mid")&&(keep_name(f,name)||added_there(f))){answer(f,in->unique,ENOTEMPTY,NULL,0);break;}
			f->count.rmdirs++;answer(f,in->unique,0,NULL,0);break;
		}
		case FUSE_STATFS:{
			fuse_statfs_out out={.st={.bsize=4096,.frsize=4096,.namelen=255}};
			answer(f,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_FLUSH:case FUSE_RELEASE:case FUSE_RELEASEDIR:answer(f,in->unique,0,NULL,0);break;
		case FUSE_FORGET:case FUSE_BATCH_FORGET:break;
		case FUSE_DESTROY:answer(f,in->unique,0,NULL,0);return false;
		default:answer(f,in->unique,ENOSYS,NULL,0);break;
	}
	return true;
}

static void serve_all(fake f,int report){
	uint8_t*input=malloc(65536);
	char options[96];
	f.fd=open("/dev/fuse",O_RDWR);
	snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0,group_id=0",f.fd);
	if(!input||f.fd<0||mount("tree-race",MOUNT,"fuse",0,options)<0)_exit(1);
	(void)write(report,"R",1);
	for(;;){
		ssize_t length=read(f.fd,input,65536);
		if(length<0&&errno==EINTR)continue;
		if(length<=0||!serve(&f,(void*)input))break;
	}
	(void)write(report,&f.count,sizeof(f.count));
	_exit(0);
}

/* Have act meet a scene: what it returns, and what it removed there. */
int race_play(scene scene,unsigned arm,unsigned looks,int(*act)(void*arg),void*arg,counts*count){
	int report[2],result=-1;
	struct statfs st;
	char ready=0;
	*count=(counts){0};
	(void)unlink(VICTIM "/added");
	(void)unlink(INSIDE "/added");
	fill(VICTIM "/keep","victim");
	(void)RUN("/bin/rm","-rf",OUT);
	if(pipe(report)<0)return -1;
	pid_t pid=fork();
	if(!pid){close(report[0]);serve_all((fake){.scene=scene,.arm=arm,.looks=looks},report[1]);}
	close(report[1]);
	check(pid>0&&read(report[0],&ready,1)==1&&ready=='R',"mount a filesystem that changes while it is walked");
	if(ready=='R'){
		result=act(arg);
		(void)statfs(MOUNT,&st);
		check(umount(MOUNT)==0,"unmount the filesystem that changes");
		check(read(report[0],count,sizeof(*count))==(ssize_t)sizeof(*count),"read what was removed there");
	}
	close(report[0]);
	if(pid>0)(void)waitpid(pid,NULL,0);
	return result;
}

void race_setup(void){
	(void)RUN("/bin/rm","-rf",BASE);
	mkdir(BASE,0755);mkdir(MOUNT,0755);mkdir(VICTIM,0755);mkdir(INSIDE,0755);
	mkdir(SOURCE,0755);mkdir(SOURCE "/mid",0755);fill(SOURCE "/mid/keep","source");
	mkdir(SOURCE "/fresh",0755);mkdir(FRESH,0755);fill(FRESH "/added","source");
}

bool race_deep_make(const char*top){
	int fd,at=open(BASE,O_RDONLY|O_DIRECTORY);
	bool ok=at>=0&&mkdirat(at,top,0755)==0;
	fd=ok?openat(at,top,O_RDONLY|O_DIRECTORY):-1;
	if(at>=0)close(at);
	for(int level=0;level<DEEP_LEVELS&&fd>=0;level++){
		int file=openat(fd,"f",O_WRONLY|O_CREAT|O_EXCL,0644);
		at=fd;
		if(file>=0)close(file);
		fd=file>=0&&mkdirat(at,"d",0755)==0?openat(at,"d",O_RDONLY|O_DIRECTORY):-1;
		close(at);
	}
	if(fd<0)return false;
	close(fd);
	return true;
}

bool race_deep_full(const char*top){
	char path[DEEP_LEVELS*2+64];
	size_t length=(size_t)snprintf(path,sizeof(path),"%s",top);
	struct stat st;
	for(int level=1;level<DEEP_LEVELS;level++){memcpy(path+length,"/d",2);length+=2;}
	memcpy(path+length,"/f",3);
	return stat(path,&st)==0&&S_ISREG(st.st_mode);
}

void race_many_make(void){
	char path[64];
	int made=0;
	mkdir(BASE "/many",0755);
	for(int i=0;i<MANY_FILES;i++){
		snprintf(path,sizeof(path),BASE "/many/a-file-with-a-longer-name-%d",i);
		int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0644);
		if(fd>=0){close(fd);made++;}
	}
	check(made==MANY_FILES,"make a directory of many files");
}
