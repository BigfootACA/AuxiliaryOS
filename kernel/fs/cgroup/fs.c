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
#include<kernel/task/signal.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/cgroup.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/capable.h>

#define CGROUP2_SUPER_MAGIC 0x63677270
#define CGROUP_DIR_MODE 0755

static const struct{
	const char*name;
	mode_t mode;
}cg_files[CG_KINDS]={
	[CG_PROCS]={"cgroup.procs",0644},
	[CG_THREADS]={"cgroup.threads",0644},
	[CG_EVENTS]={"cgroup.events",0444},
	[CG_KILL]={"cgroup.kill",0200},
	[CG_SIGNAL]={"cgroup.signal",0200},
	[CG_CONTROLLERS]={"cgroup.controllers",0444},
	[CG_SUBTREE]={"cgroup.subtree_control",0644},
	[CG_TYPE]={"cgroup.type",0444},
	[CG_CPUSET_CPUS]={"cpuset.cpus",0644},
	[CG_CPUSET_CPUS_EFFECTIVE]={"cpuset.cpus.effective",0444},
	[CG_CPUSET_MEMS]={"cpuset.mems",0644},
	[CG_CPUSET_MEMS_EFFECTIVE]={"cpuset.mems.effective",0444},
	[CG_MEMORY_CURRENT]={"memory.current",0444},
	[CG_MEMORY_MAX]={"memory.max",0644},
	[CG_MEMORY_EVENTS]={"memory.events",0444},
	[CG_MEMORY_STAT]={"memory.stat",0444},
	[CG_MEMORY_PEAK]={"memory.peak",0444},
	[CG_MEMORY_RECLAIM]={"memory.reclaim",0200},
};

void cgroup_init_perms(cgroup*cg,uid_t uid,gid_t gid){
	for(unsigned kind=0;kind<CG_KINDS;kind++)
		cg->perms[kind]=(cgroup_perm){uid,gid,kind==CG_DIR?CGROUP_DIR_MODE:cg_files[kind].mode};
}

/*
 * What a file is: a group's folder or one of its files, and what
 * cgroup.events said last; and what it said when read from the start,
 * which the reads after that go on through, under lock. Made again for
 * each, a list whose start changed in between would shift under them,
 * and a number cut by one read would be finished by another's digits.
 * Writes through one handle go one after another, as on Linux.
 */
typedef struct cg_handle{
	cgroup*cg;
	uint8_t kind;
	uint64_t seen;
	mutex write_lock;
	spinlock lock;
	char*text;
	size_t len;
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
	h->lock=(spinlock)spinlock_initiator;
	mutex_init(&h->write_lock,"cgroup-write");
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

static int cg_get_perm(file*fo,file_perm*perm){
	cg_handle*handle=handle_of(fo);
	if(!handle||!perm)return EINVAL;
	spinlock_lock(&cgroup_lock);
	cgroup_perm value=handle->cg->perms[handle->kind];
	spinlock_unlock(&cgroup_lock);
	*perm=(file_perm){.uid=value.uid,.gid=value.gid,.mode=value.mode};
	return 0;
}

static int cg_set_perm(file*fo,unsigned what,const file_perm*perm){
	cg_handle*handle=handle_of(fo);
	perm_cred cred;
	bool admin;
	if(!handle||!perm)return EINVAL;
	if(what&FILE_PERM_ACL)return ENOTSUP;
	file_get_open_cred(fo,&cred);
	admin=perm_cred_capable(&cred,NS_CAP_SYS_ADMIN);
	spinlock_lock(&cgroup_lock);
	cgroup_perm*value=&handle->cg->perms[handle->kind];
	if(!admin&&!value->uid&&cgroup_system_locked(handle->cg)){
		spinlock_unlock(&cgroup_lock);
		return EPERM;
	}
	if(what&FILE_PERM_OWNER)value->uid=perm->uid;
	if(what&FILE_PERM_GROUP)value->gid=perm->gid;
	if(what&FILE_PERM_MODE)value->mode=perm->mode&0777;
	spinlock_unlock(&cgroup_lock);
	return 0;
}

static int cg_mount(filesystem*fs,file*root){
	cgroup_namespace*ns;
	cgroup*cg;
	if(!fs->userdata){
		ns=cgroup_ns_current();
		cg=cgroup_ns_root(ns);
		ns_put(ns?&ns->ns:NULL);
		if(!cg)cg=cgroup_root_get();
		fs->userdata=cg;
	}
	cg=cgroup_get(fs->userdata);
	if(!cg)return ENOMEM;
	return attach(root,cg,CG_DIR);
}

static int cg_umount(filesystem*fs){
	cgroup*root=fs->userdata;
	fs->userdata=NULL;
	cgroup_put(root);
	return 0;
}

static int kind_of(const char*name){
	for(int k=CG_PROCS;k<CG_KINDS;k++)if(!strcmp(name,cg_files[k].name))return k;
	return -1;
}

static int cpuset_kind(uint8_t kind,enum cgroup_cpuset_file*out){
	switch(kind){
		case CG_CPUSET_CPUS:*out=CGROUP_CPUSET_CPUS;return 0;
		case CG_CPUSET_CPUS_EFFECTIVE:*out=CGROUP_CPUSET_CPUS_EFFECTIVE;return 0;
		case CG_CPUSET_MEMS:*out=CGROUP_CPUSET_MEMS;return 0;
		case CG_CPUSET_MEMS_EFFECTIVE:*out=CGROUP_CPUSET_MEMS_EFFECTIVE;return 0;
		case CG_SUBTREE:*out=CGROUP_CPUSET_SUBTREE;return 0;
		default:return EINVAL;
	}
}

static int memory_kind(uint8_t kind,enum cgroup_memory_file*out){
	switch(kind){
		case CG_MEMORY_CURRENT:*out=CGROUP_MEMORY_CURRENT;return 0;
		case CG_MEMORY_MAX:*out=CGROUP_MEMORY_MAX;return 0;
		case CG_MEMORY_EVENTS:*out=CGROUP_MEMORY_EVENTS;return 0;
		case CG_MEMORY_STAT:*out=CGROUP_MEMORY_STAT;return 0;
		case CG_MEMORY_PEAK:*out=CGROUP_MEMORY_PEAK;return 0;
		case CG_MEMORY_RECLAIM:*out=CGROUP_MEMORY_RECLAIM;return 0;
		default:return EINVAL;
	}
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
	if(!(fo=file_new_child_open_cred(parent,name,kind>=0?FILE_NORMAL:FILE_FOLDER))){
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
	perm_cred cred;
	file_get_open_cred(parent,&cred);
	if((r=cgroup_mkdir(p->cg,name,&cg,&cred)))return r;
	if(!(fo=file_new_child_open_cred(parent,name,FILE_FOLDER))){
		(void)cgroup_rmdir(cg,&cred);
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
	perm_cred cred;
	file_get_open_cred(fo,&cred);
	return cgroup_rmdir(h->cg,&cred);
}

static int cg_close(file*fo){
	cg_handle*h=handle_of(fo);
	if(!h)return 0;
	fo->userdata=NULL;
	cgroup_put(h->cg);
	free(h->text);
	free(h);
	return 0;
}

static int cg_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	cg_handle*h=handle_of(fo);
	size_t i=0;
	int r=ENOENT;
	if(!h||h->kind!=CG_DIR)return ENOTDIR;
	if(index<CG_KINDS-1){
		info->ino=h->cg->id*CG_KINDS+index+1;
		info->type=FILE_DT_REG;
		return strlcpy(name,cg_files[index+1].name,len)>=len?ENAMETOOLONG:0;
	}
	index-=CG_KINDS-1;
	spinlock_lock(&cgroup_lock);
	for(list*l=h->cg->children.head;l;l=list_next(l),i++){
		if(i!=index)continue;
		cgroup*child=container_of(l,cgroup,sibling);
		r=strlcpy(name,child->name,len)>=len?ENAMETOOLONG:0;
		info->ino=child->id*CG_KINDS+CG_DIR;
		info->type=FILE_DT_DIR;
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
	enum cgroup_cpuset_file which;
	enum cgroup_memory_file memory;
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
		case CG_CONTROLLERS:return (text=strdup("cpuset\nmemory\n"))?(*len=14,text):NULL;
		case CG_CPUSET_CPUS:
		case CG_CPUSET_CPUS_EFFECTIVE:
		case CG_CPUSET_MEMS:
		case CG_CPUSET_MEMS_EFFECTIVE:
		case CG_SUBTREE:
			if(!(text=malloc(1024)))return NULL;
			if(cpuset_kind(h->kind,&which)||
				cgroup_cpuset_text(h->cg,which,text,1024)){
				free(text);
				return NULL;
			}
			*len=strlen(text);
			return text;
		case CG_MEMORY_CURRENT:
		case CG_MEMORY_MAX:
		case CG_MEMORY_EVENTS:
		case CG_MEMORY_STAT:
		case CG_MEMORY_PEAK:
			if(memory_kind(h->kind,&memory)||!(text=malloc(512)))return NULL;
			if(cgroup_memory_text(h->cg,memory,text,512)){
				free(text);
				return NULL;
			}
			*len=strlen(text);
			return text;
		default:return NULL;
	}
}

static int cg_read(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos){
	cg_handle*h=handle_of(fo);
	size_t len=0,copy;
	char*text=NULL;
	off_t off=file_io_offset(fo,pos);
	*reads=0;
	if(!h)return EBADF;
	if(h->kind==CG_DIR)return EISDIR;
	if(h->kind==CG_KILL)return EINVAL;
	if(off<0)off=0;
	// what it says now from the start, else what it said then, made now only if it never was
	if((off==0||!h->text)&&!(text=content(h,&len,off==0)))return ENOMEM;
	spinlock_lock(&h->lock);
	if(text){
		char*old=h->text;
		h->text=text;
		h->len=len;
		text=old;
	}
	copy=(size_t)off<h->len?MIN(h->len-(size_t)off,to_read):0;
	memcpy(buff,h->text+off,copy);
	spinlock_unlock(&h->lock);
	file_io_advance(fo,pos,copy);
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

static int cg_write(
	file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos
){
	cg_handle*h=handle_of(fo);
	long value;
	int r;
	(void)pos;
	enum cgroup_cpuset_file which;
	perm_cred cred;
	*writes=0;
	if(!h)return EBADF;
	file_get_open_cred(fo,&cred);
	(void)mutex_lock_uninterruptible(&h->write_lock);
	switch(h->kind){
		case CG_PROCS:
		case CG_THREADS:
			if((r=parse_number(buff,to_write,&value)))break;
			// an id, not what one would be once cut down to fit
			if(value<0||value>INT32_MAX){
				r=EINVAL;
				break;
			}
			// 0 is the writer itself: its process, or to cgroup.threads the thread that writes
			if(!value&&task_current())value=h->kind==CG_THREADS?task_current()->pid:task_current()->tgid;
			r=cgroup_attach(h->cg,(pid_t)value,h->kind==CG_THREADS,&cred);
			break;
		case CG_KILL:
			if((r=parse_number(buff,to_write,&value)))break;
			// as on Linux, the root has none: everything but init is too much to ask for in one write
			r=value==1&&h->cg!=&cgroup_root?cgroup_kill(h->cg,&cred):EINVAL;
			break;
		case CG_SIGNAL:
			if((r=parse_number(buff,to_write,&value)))break;
			r=h->cg!=&cgroup_root&&value>0&&value<NSIG?cgroup_signal(h->cg,value,&cred):EINVAL;
			break;
		case CG_SUBTREE:
			r=cgroup_cpuset_set(h->cg,CGROUP_CPUSET_SUBTREE,buff,to_write,&cred);
			break;
		case CG_CPUSET_CPUS:
		case CG_CPUSET_CPUS_EFFECTIVE:
		case CG_CPUSET_MEMS:
		case CG_CPUSET_MEMS_EFFECTIVE:
			if((r=cpuset_kind(h->kind,&which))==0)
				r=cgroup_cpuset_set(h->cg,which,buff,to_write,&cred);
			break;
		case CG_MEMORY_MAX:
			r=cgroup_memory_set_max(h->cg,buff,to_write);
			break;
		case CG_MEMORY_RECLAIM:
			r=cgroup_memory_reclaim_write(h->cg,buff,to_write);
			break;
		default:r=EINVAL;
	}
	mutex_unlock(&h->write_lock);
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

// a shell redirect truncates first: there is nothing to cut, as on Linux
static int cg_truncate(file*fo,uint64_t size){
	(void)fo;
	(void)size;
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
	.fs_umount=cg_umount,
	.fs_statfs=cg_statfs,
	.fs_open=cg_open,
	.fs_create=cg_create,
	.fs_remove=cg_remove,
	.fs_close=cg_close,
	.fs_readdir=cg_readdir,
	.fs_read=cg_read,
	.fs_write=cg_write,
	.fs_poll=cg_poll,
	.fs_truncate=cg_truncate,
	.fs_get_size=cg_get_size,
	.fs_get_perm=cg_get_perm,
	.fs_set_perm=cg_set_perm,
	.perm_uses_open_cred=true,
	.write_skips_perm_lock=true,
};
REGISTER_FILESYSTEM_DRIVER(cgroup2_driver);

int cgroup_init(void){
	cgroup_init_perms(&cgroup_root,0,0);
	file*at=NULL;
	int r;
	if((r=cgroup_cpuset_refresh(&cgroup_root)))return r;
	if((r=file_open(NULL,&at,"/sys/fs/cgroup",FILE_PATH|FILE_DIR)))return r;
	r=filesystem_mount_ex(at,"cgroup2","cgroup2",NULL,MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL);
	file_unref(at);
	if(!r)log_info("mounted cgroup2 at /sys/fs/cgroup");
	return r;
}
