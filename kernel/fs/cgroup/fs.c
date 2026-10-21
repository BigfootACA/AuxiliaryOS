/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The cgroup2 filesystem: a folder per group, mkdir and rmdir to make and
 * remove them, and in each the files Linux has for a group with no
 * controllers. cgroup.events tells a poller of a change with POLLPRI
 * until it reads the file again, as Linux does.
 */
#include"cgroup-private.h"
#include<poll.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<kernel/task/poll.h>

#define CGROUP2_SUPER_MAGIC 0x63677270
#define CGROUP_DIR_MODE 0755

enum cg_kind{
	CG_DIR,
	CG_PROCS,
	CG_THREADS,
	CG_EVENTS,
	CG_KILL,
	CG_CONTROLLERS,
	CG_SUBTREE,
	CG_TYPE,
	CG_KINDS,
};

static const struct{
	const char*name;
	mode_t mode;
}cg_files[CG_KINDS]={
	[CG_PROCS]={"cgroup.procs",0644},
	[CG_THREADS]={"cgroup.threads",0644},
	[CG_EVENTS]={"cgroup.events",0444},
	[CG_KILL]={"cgroup.kill",0200},
	[CG_CONTROLLERS]={"cgroup.controllers",0444},
	[CG_SUBTREE]={"cgroup.subtree_control",0644},
	[CG_TYPE]={"cgroup.type",0444},
};

// what a file is: a group's folder or one of its files, and what cgroup.events said last
typedef struct cg_handle{
	cgroup*cg;
	uint8_t kind;
	uint64_t seen;
}cg_handle;

// a handle on cg, whose reference it takes over
static int attach(file*fo,cgroup*cg,uint8_t kind){
	cg_handle*h=zalloc(sizeof(*h));
	if(!h){
		cgroup_put(cg);
		return ENOMEM;
	}
	h->cg=cg;
	h->kind=kind;
	spinlock_lock(&cgroup_lock);
	h->seen=cg->events;
	spinlock_unlock(&cgroup_lock);
	fo->userdata=h;
	fo->type=kind==CG_DIR?FILE_FOLDER:FILE_NORMAL;
	fo->mode=kind==CG_DIR?CGROUP_DIR_MODE:cg_files[kind].mode;
	fo->ino=cg->id*CG_KINDS+kind;
	return 0;
}

static cg_handle*handle_of(file*fo){
	return fo?fo->userdata:NULL;
}

static int cg_mount(filesystem*fs,file*root){
	(void)fs;
	spinlock_lock(&cgroup_lock);
	cgroup_get_locked(&cgroup_root);
	spinlock_unlock(&cgroup_lock);
	return attach(root,&cgroup_root,CG_DIR);
}

static int kind_of(const char*name){
	for(int k=CG_PROCS;k<CG_KINDS;k++)if(!strcmp(name,cg_files[k].name))return k;
	return -1;
}

static int cg_open(file*parent,file**out,const char*name,file_flag flag){
	cg_handle*p=handle_of(parent);
	cgroup*cg;
	file*fo;
	int kind,r;
	(void)flag;
	if(!p||p->kind!=CG_DIR)return ENOTDIR;
	kind=kind_of(name);
	spinlock_lock(&cgroup_lock);
	if(kind>=0)cg=cgroup_get_locked(p->cg);
	else if((cg=cgroup_child_locked(p->cg,name)))cgroup_get_locked(cg);
	spinlock_unlock(&cgroup_lock);
	if(!cg)return ENOENT;
	if(!(fo=file_new_child(parent,name,kind>=0?FILE_NORMAL:FILE_FOLDER))){
		cgroup_put(cg);
		return ENOMEM;
	}
	if((r=attach(fo,cg,kind>=0?(uint8_t)kind:CG_DIR))){
		file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

static int cg_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	cg_handle*p=handle_of(parent);
	cgroup*cg;
	file*fo;
	int r;
	(void)mode;
	if(!p||p->kind!=CG_DIR)return ENOTDIR;
	// only groups are made here, never files
	if(!has_bit(flag,FILE_DIR))return EPERM;
	if(kind_of(name)>=0)return EEXIST;
	if((r=cgroup_mkdir(p->cg,name,&cg)))return r;
	if(!(fo=file_new_child(parent,name,FILE_FOLDER))){
		(void)cgroup_rmdir(cg);
		cgroup_put(cg);
		return ENOMEM;
	}
	if((r=attach(fo,cg,CG_DIR))){
		file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

static int cg_remove(file*fo){
	cg_handle*h=handle_of(fo);
	if(!h)return EBADF;
	if(h->kind!=CG_DIR)return EPERM;
	return cgroup_rmdir(h->cg);
}

static int cg_close(file*fo){
	cg_handle*h=handle_of(fo);
	if(!h)return 0;
	fo->userdata=NULL;
	cgroup_put(h->cg);
	free(h);
	return 0;
}

static int cg_readdir(file*fo,size_t index,char*name,size_t len){
	cg_handle*h=handle_of(fo);
	size_t i=0;
	int r=ENOENT;
	if(!h||h->kind!=CG_DIR)return ENOTDIR;
	if(index<CG_KINDS-1)return strlcpy(name,cg_files[index+1].name,len)>=len?ENAMETOOLONG:0;
	index-=CG_KINDS-1;
	spinlock_lock(&cgroup_lock);
	for(list*l=h->cg->children.head;l;l=list_next(l),i++){
		if(i!=index)continue;
		r=strlcpy(name,container_of(l,cgroup,sibling)->name,len)>=len?ENAMETOOLONG:0;
		break;
	}
	spinlock_unlock(&cgroup_lock);
	return r;
}

// the ids in a group, one to a line
static char*list_text(cgroup*cg,bool threads,size_t*len){
	size_t cap=64,count,n;
	pid_t*ids=NULL;
	char*text;
	for(;;){
		pid_t*grown=realloc(ids,cap*sizeof(*ids));
		if(!grown){
			free(ids);
			return NULL;
		}
		ids=grown;
		n=cgroup_list(cg,threads,ids,cap,&count);
		if(count<=cap)break;
		cap=count+16;
	}
	if((text=malloc(n*12+1))){
		*len=0;
		text[0]=0;
		for(size_t i=0;i<n;i++)*len+=(size_t)sprintf(text+*len,"%d\n",(int)ids[i]);
	}
	free(ids);
	return text;
}

// what a file says now, from the start; fresh when it is read from there
static char*content(cg_handle*h,size_t*len,bool fresh){
	char*text=NULL;
	switch(h->kind){
		case CG_PROCS:return list_text(h->cg,false,len);
		case CG_THREADS:return list_text(h->cg,true,len);
		case CG_EVENTS:
			if((text=malloc(32))){
				spinlock_lock(&cgroup_lock);
				*len=(size_t)sprintf(text,"populated %d\nfrozen 0\n",h->cg->populated?1:0);
				/*
				 * What a poller has heard of now, only once it reads from
				 * the start: the read that finds the end returns nothing
				 * of a change that came after the first.
				 */
				if(fresh)h->seen=h->cg->events;
				spinlock_unlock(&cgroup_lock);
			}
			return text;
		case CG_TYPE:return (text=strdup("domain\n"))?(*len=7,text):NULL;
		case CG_CONTROLLERS:
		case CG_SUBTREE:return (text=strdup(""))?(*len=0,text):NULL;
		default:return NULL;
	}
}

static int cg_read(file*fo,void*buff,size_t to_read,size_t*reads){
	cg_handle*h=handle_of(fo);
	size_t len=0,copy;
	char*text;
	*reads=0;
	if(!h)return EBADF;
	if(h->kind==CG_DIR)return EISDIR;
	if(h->kind==CG_KILL)return EINVAL;
	if(fo->pos<0)fo->pos=0;
	if(!(text=content(h,&len,fo->pos==0)))return ENOMEM;
	copy=(size_t)fo->pos<len?MIN(len-(size_t)fo->pos,to_read):0;
	memcpy(buff,text+fo->pos,copy);
	fo->pos+=(off_t)copy;
	*reads=copy;
	free(text);
	return 0;
}

// the one number written, whitespace around it
static int parse_number(const char*buf,size_t len,long*out){
	char text[32],*end;
	if(len>=sizeof(text))return EINVAL;
	memcpy(text,buf,len);
	text[len]=0;
	*out=strtol(text,&end,10);
	while(*end==' '||*end=='\n'||*end=='\t')end++;
	return end==text||*end?EINVAL:0;
}

static int cg_write(file*fo,const void*buff,size_t to_write,size_t*writes){
	cg_handle*h=handle_of(fo);
	long value;
	int r;
	*writes=0;
	if(!h)return EBADF;
	switch(h->kind){
		case CG_PROCS:
		case CG_THREADS:
			if((r=parse_number(buff,to_write,&value)))return r;
			// 0 is the writer itself
			if(!value)value=task_current()?task_current()->tgid:0;
			r=cgroup_attach(h->cg,(pid_t)value,h->kind==CG_THREADS);
			break;
		case CG_KILL:
			if((r=parse_number(buff,to_write,&value)))return r;
			r=value==1?cgroup_kill(h->cg):EINVAL;
			break;
		case CG_SUBTREE:
			// there are no controllers to enable, so only nothing may be asked for
			for(size_t i=0;i<to_write;i++){
				char c=((const char*)buff)[i];
				if(c!=' '&&c!='\n'&&c!='\t')return EINVAL;
			}
			r=0;
			break;
		default:return EINVAL;
	}
	if(!r)*writes=to_write;
	return r;
}

static uint32_t cg_poll(file*fo,poll_table*table){
	cg_handle*h=handle_of(fo);
	uint32_t mask=POLLIN|POLLRDNORM;
	if(!h)return POLLNVAL;
	if(h->kind!=CG_EVENTS)return mask|POLLOUT|POLLWRNORM;
	poll_wait_key(fo,&cgroup_events_wait,table,POLLPRI|POLLERR|POLLIN);
	spinlock_lock(&cgroup_lock);
	if(h->seen!=h->cg->events)mask|=POLLPRI|POLLERR;
	spinlock_unlock(&cgroup_lock);
	return mask;
}

static int cg_get_size(file*fo,size_t*size){
	(void)fo;
	*size=0;
	return 0;
}

static int cg_statfs(filesystem*fs,struct statfs*st){
	(void)fs;
	st->f_type=CGROUP2_SUPER_MAGIC;
	st->f_namelen=FILE_NAME_MAX-1;
	return 0;
}

static fs_driver cgroup2_driver={
	.name="cgroup2",
	.sign=CGROUP2_SUPER_MAGIC,
	.fs_mount=cg_mount,
	.fs_statfs=cg_statfs,
	.fs_open=cg_open,
	.fs_create=cg_create,
	.fs_remove=cg_remove,
	.fs_close=cg_close,
	.fs_readdir=cg_readdir,
	.fs_read=cg_read,
	.fs_write=cg_write,
	.fs_poll=cg_poll,
	.fs_get_size=cg_get_size,
};
REGISTER_FILESYSTEM_DRIVER(cgroup2_driver);

int cgroup_init(void){
	file*at=NULL;
	int r;
	if((r=file_open(NULL,&at,"/sys/fs/cgroup",FILE_PATH|FILE_DIR)))return r;
	r=filesystem_mount_ex(at,"cgroup2","cgroup2",NULL,MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL);
	file_unref(at);
	if(!r)log_info("mounted cgroup2 at /sys/fs/cgroup");
	return r;
}
