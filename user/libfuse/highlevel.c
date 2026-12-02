/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"private.h"
#include<fuse3/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<unistd.h>

typedef struct fuse_node{
	struct fuse_node*next;
	uint64_t ino,lookups;
	unsigned opens,hidden;
	int deleted,directory,cleanup_pending;
	char*path;
}fuse_node;

struct fuse{
	struct fuse_session*se;
	struct fuse_operations op;
	struct fuse_config cfg;
	void*data;
	fuse_node*nodes;
	uint64_t next,next_hidden;
};
static struct fuse_context current;

struct fuse_context*fuse_get_context(void){return &current;}
struct fuse_session*fuse_get_session(struct fuse*f){return f->se;}

static struct fuse*fuse_high_req(fuse_req_t req){
	struct fuse*f=fuse_req_userdata(req);
	const struct fuse_ctx*ctx=fuse_req_ctx(req);
	current=(struct fuse_context){.fuse=f,.uid=ctx->uid,.gid=ctx->gid,.pid=ctx->pid,
		.umask=ctx->umask,.private_data=f->data};
	return f;
}

static fuse_node*fuse_node_id(struct fuse*f,uint64_t ino){
	for(fuse_node*n=f->nodes;n;n=n->next)if(n->ino==ino)return n;
	return NULL;
}

static fuse_node*fuse_node_find(struct fuse*f,const char*path){
	for(fuse_node*n=f->nodes;n;n=n->next)if(!strcmp(n->path,path))return n;
	return NULL;
}

static void fuse_node_drop(struct fuse*f,fuse_node*n){
	fuse_node**at=&f->nodes;
	if(!n||n->ino==1||n->lookups||n->opens||n->cleanup_pending)return;
	while(*at&&*at!=n)at=&(*at)->next;
	if(*at)*at=n->next;
	free(n->path);free(n);
}

static fuse_node*fuse_node_path(struct fuse*f,const char*path){
	fuse_node*n;
	for(n=f->nodes;n;n=n->next)if(!n->deleted&&!strcmp(n->path,path))return n;
	if(!(n=calloc(1,sizeof(*n))))return NULL;
	if(!(n->path=strdup(path))){free(n);return NULL;}
	n->ino=f->next++;n->next=f->nodes;f->nodes=n;
	return n;
}

static int fuse_path(struct fuse*f,uint64_t parent,const char*name,char*out,size_t size){
	fuse_node*n=fuse_node_id(f,parent);
	int length;
	if(!n)return -ESTALE;
	length=snprintf(out,size,"%s%s%s",n->path,strcmp(n->path,"/")?"/":"",name);
	return length<0||(size_t)length>=size?-ENAMETOOLONG:0;
}

static int fuse_hidden_path(struct fuse*f,const char*path,char**result){
	const char*slash=strrchr(path,'/');
	struct stat st;
	*result=NULL;
	if(!slash||!f->op.getattr)return -ENOSYS;
	size_t prefix=(size_t)(slash-path)+1;
	for(unsigned attempt=0;attempt<100;attempt++){
		char suffix[64],*hidden;
		snprintf(suffix,sizeof(suffix),".fuse_hidden%08x%08x",(unsigned)getpid(),
			(unsigned)f->next_hidden++);
		size_t size=prefix+strlen(suffix)+1;
		if(!(hidden=malloc(size)))return -ENOMEM;
		memcpy(hidden,path,prefix);strcpy(hidden+prefix,suffix);
		if(!fuse_node_find(f,hidden)){
			int r=f->op.getattr(hidden,&st,NULL);
			if(r==-ENOENT){*result=hidden;return 0;}
			if(r){free(hidden);return r;}
		}
		free(hidden);
	}
	return -EEXIST;
}

static int fuse_hide(struct fuse*f,fuse_node*n){
	char*hidden;
	int r;
	if(!n||!f->op.rename)return -ENOSYS;
	if((r=fuse_hidden_path(f,n->path,&hidden)))return r;
	if((r=f->op.rename(n->path,hidden,0))){
		free(hidden);
		return r;
	}
	free(n->path);n->path=hidden;n->hidden=1;
	return 0;
}

static int fuse_restore(struct fuse*f,fuse_node*n,const char*path){
	char*restore;
	int r;
	if(!n||!n->hidden||!f->op.rename)return -EIO;
	if(!(restore=strdup(path)))return -ENOMEM;
	if((r=f->op.rename(n->path,path,0))){free(restore);return r;}
	free(n->path);n->path=restore;n->hidden=0;
	return 0;
}

static int fuse_remove_hidden(struct fuse*f,fuse_node*n){
	int r;
	if(!n||!n->hidden)return 0;
	if(n->directory)r=f->op.rmdir?f->op.rmdir(n->path):-ENOSYS;
	else r=f->op.unlink?f->op.unlink(n->path):-ENOSYS;
	if(!r)n->deleted=1,n->cleanup_pending=0;
	return r;
}

static int fuse_high_entry(struct fuse*f,const char*path,struct fuse_file_info*fi,
	struct fuse_entry_param*entry
){
	fuse_node*n;
	int r;
	memset(entry,0,sizeof(*entry));
	if(!f->op.getattr)return -ENOSYS;
	if((r=f->op.getattr(path,&entry->attr,fi)))return r;
	if(!(n=fuse_node_path(f,path)))return -ENOMEM;
	n->lookups++;
	entry->ino=n->ino;entry->generation=1;
	n->directory=S_ISDIR(entry->attr.st_mode);
	if(!f->cfg.use_ino||!entry->attr.st_ino)entry->attr.st_ino=n->ino;
	entry->attr_timeout=f->cfg.attr_timeout;entry->entry_timeout=f->cfg.entry_timeout;
	return 0;
}

static void high_init(void*data,struct fuse_conn_info*conn){
	struct fuse*f=data;
	current=(struct fuse_context){.fuse=f,.private_data=f->data};
	if(f->op.init)f->data=f->op.init(conn,&f->cfg);
	conn->want&=~FUSE_CAP_READDIRPLUS;
}

static void high_destroy(void*data){
	struct fuse*f=data;
	for(fuse_node*n=f->nodes;n;n=n->next)if(n->cleanup_pending){
		int r=fuse_remove_hidden(f,n);
		if(r)fprintf(stderr,"fuse: hidden cleanup failed for %s: %s\n",n->path,strerror(r<0?-r:r));
	}
	if(f->op.destroy)f->op.destroy(f->data);
}

static void high_lookup(fuse_req_t req,fuse_ino_t parent,const char*name){
	struct fuse*f=fuse_high_req(req);
	struct fuse_entry_param entry;
	char path[1024];
	int r=fuse_path(f,parent,name,path,sizeof(path));
	if(!r)r=fuse_high_entry(f,path,NULL,&entry);
	if(r)fuse_reply_err(req,-r);
	else if(fuse_reply_entry(req,&entry)){
		fuse_node*n=fuse_node_id(f,entry.ino);
		if(n){n->lookups--;fuse_node_drop(f,n);}
	}
}

static void high_forget(fuse_req_t req,fuse_ino_t ino,uint64_t count){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	if(n){
		n->lookups=count<n->lookups?n->lookups-count:0;
		if(!n->opens&&n->cleanup_pending)(void)fuse_remove_hidden(f,n);
		fuse_node_drop(f,n);
	}
	fuse_reply_none(req);
}

static void high_getattr(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	struct stat st={0};
	int r=n?(f->op.getattr?f->op.getattr(n->path,&st,fi):-ENOSYS):-ESTALE;
	if(!f->cfg.use_ino||!st.st_ino)st.st_ino=ino;
	if(r)fuse_reply_err(req,-r);else fuse_reply_attr(req,&st,f->cfg.attr_timeout);
}

static void high_setattr(fuse_req_t req,fuse_ino_t ino,struct stat*st,int what,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?0:-ESTALE;
	if(!r&&(what&FATTR_MODE))r=f->op.chmod?f->op.chmod(n->path,st->st_mode,fi):-ENOSYS;
	if(!r&&(what&(FATTR_UID|FATTR_GID)))r=f->op.chown?f->op.chown(n->path,
		what&FATTR_UID?st->st_uid:(uid_t)-1,what&FATTR_GID?st->st_gid:(gid_t)-1,fi):-ENOSYS;
	if(!r&&(what&FATTR_SIZE))r=f->op.truncate?f->op.truncate(n->path,st->st_size,fi):-ENOSYS;
	if(!r&&(what&(FATTR_ATIME|FATTR_MTIME|FATTR_ATIME_NOW|FATTR_MTIME_NOW))){
		struct timespec tv[2]={st->st_atim,st->st_mtim};
		if(!(what&FATTR_ATIME))tv[0].tv_nsec=UTIME_OMIT;
		if(!(what&FATTR_MTIME))tv[1].tv_nsec=UTIME_OMIT;
		if(what&FATTR_ATIME_NOW)tv[0].tv_nsec=UTIME_NOW;
		if(what&FATTR_MTIME_NOW)tv[1].tv_nsec=UTIME_NOW;
		r=f->op.utimens?f->op.utimens(n->path,tv,fi):-ENOSYS;
	}
	if(r)fuse_reply_err(req,-r);else high_getattr(req,ino,fi);
}

static void high_open_common(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi,int directory){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?0:-ESTALE;
	if(!r&&directory&&f->op.opendir)r=f->op.opendir(n->path,fi);
	if(!r&&!directory&&f->op.open)r=f->op.open(n->path,fi);
	if(r)fuse_reply_err(req,-r);
	else{
		n->opens++;
		if(f->cfg.direct_io)fi->direct_io=1;
		if(f->cfg.kernel_cache)fi->keep_cache=1;
		if(fuse_reply_open(req,fi)){
			if(directory&&f->op.releasedir)(void)f->op.releasedir(n->path,fi);
			if(!directory&&f->op.release)(void)f->op.release(n->path,fi);
			n->opens--;fuse_node_drop(f,n);
		}
	}
}
static void high_open(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){high_open_common(req,ino,fi,0);}
static void high_opendir(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){high_open_common(req,ino,fi,1);}

static void high_read(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	char*buf=malloc(size?:1);
	int r=buf?(n?(f->op.read?f->op.read(n->path,buf,size,off,fi):-ENOSYS):-ESTALE):-ENOMEM;
	if(r<0||(size_t)r>size)fuse_reply_err(req,r<0?-r:EIO);
	else fuse_reply_buf(req,buf,r);
	free(buf);
}

static void high_write(fuse_req_t req,fuse_ino_t ino,const char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?(f->op.write?f->op.write(n->path,buf,size,off,fi):-ENOSYS):-ESTALE;
	if(r<0||(size_t)r>size)fuse_reply_err(req,r<0?-r:EIO);else fuse_reply_write(req,r);
}

static void high_release_common(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi,int directory){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=0;
	if(n){
		if(directory&&f->op.releasedir)r=f->op.releasedir(n->path,fi);
		if(!directory&&f->op.release)r=f->op.release(n->path,fi);
		if(n->opens)n->opens--;
		if(!n->opens&&n->cleanup_pending){int cleanup=fuse_remove_hidden(f,n);if(!r)r=cleanup;}
		fuse_node_drop(f,n);
	}
	fuse_reply_err(req,r<0?-r:0);
}
static void high_release(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){high_release_common(req,ino,fi,0);}
static void high_releasedir(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){high_release_common(req,ino,fi,1);}

static void high_flush(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?(f->op.flush?f->op.flush(n->path,fi):0):-ESTALE;
	fuse_reply_err(req,r<0?-r:0);
}

static void high_fsync_common(fuse_req_t req,fuse_ino_t ino,int data,struct fuse_file_info*fi,int directory){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?0:-ESTALE;
	if(!r&&directory&&f->op.fsyncdir)r=f->op.fsyncdir(n->path,data,fi);
	if(!r&&!directory&&f->op.fsync)r=f->op.fsync(n->path,data,fi);
	fuse_reply_err(req,r<0?-r:0);
}
static void high_fsync(fuse_req_t req,fuse_ino_t ino,int data,struct fuse_file_info*fi){high_fsync_common(req,ino,data,fi,0);}
static void high_fsyncdir(fuse_req_t req,fuse_ino_t ino,int data,struct fuse_file_info*fi){high_fsync_common(req,ino,data,fi,1);}

typedef struct fuse_fill{
	struct fuse*f;
	fuse_req_t req;
	char*buf;
	size_t size,used,index;
	off_t offset;
	const char*directory;
}fuse_fill;

static int high_fill(void*data,const char*name,const struct stat*st,off_t off,enum fuse_fill_dir_flags flags){
	fuse_fill*fill=data;
	size_t needed;
	(void)flags;
	if(strcmp(name,".")&&strcmp(name,"..")){
		char path[1024];
		int length=snprintf(path,sizeof(path),"%s%s%s",fill->directory,strcmp(fill->directory,"/")?"/":"",name);
		if(length>=0&&(size_t)length<sizeof(path))
			for(fuse_node*n=fill->f->nodes;n;n=n->next)
				if(n->hidden&&!strcmp(n->path,path))return 0;
	}
	if(!off){off=++fill->index;if(off<=fill->offset)return 0;}
	needed=fuse_add_direntry(fill->req,fill->buf+fill->used,fill->size-fill->used,name,st,off);
	if(needed>fill->size-fill->used)return 1;
	fill->used+=needed;
	return 0;
}

static void high_readdir(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	fuse_fill fill={.f=f,.req=req,.size=size,.offset=off,.directory=n?n->path:"",.buf=malloc(size?:1)};
	int r=fill.buf?(n?(f->op.readdir?f->op.readdir(n->path,&fill,high_fill,off,fi,0):-ENOSYS):-ESTALE):-ENOMEM;
	if(r)fuse_reply_err(req,-r);else fuse_reply_buf(req,fill.buf,fill.used);
	free(fill.buf);
}

static void high_create_common(fuse_req_t req,fuse_ino_t parent,const char*name,mode_t mode,struct fuse_file_info*fi){
	struct fuse*f=fuse_high_req(req);
	struct fuse_entry_param entry;
	char path[1024];
	int r=fuse_path(f,parent,name,path,sizeof(path));
	if(!r)r=fi?(f->op.create?f->op.create(path,mode,fi):-ENOSYS):(f->op.mkdir?f->op.mkdir(path,mode):-ENOSYS);
	bool created=!r;
	if(!r)r=fuse_high_entry(f,path,fi,&entry);
	if(r){
		if(created&&fi&&f->op.release)(void)f->op.release(path,fi);
		fuse_reply_err(req,-r);
	}else{
		fuse_node*n=fuse_node_id(f,entry.ino);
		if(fi)n->opens++;
		r=fi?fuse_reply_create(req,&entry,fi):fuse_reply_entry(req,&entry);
		if(r){
			if(fi){
				if(f->op.release)(void)f->op.release(path,fi);
				n->opens--;
			}
			n->lookups--;fuse_node_drop(f,n);
		}
	}
}
static void high_create(fuse_req_t req,fuse_ino_t parent,const char*name,mode_t mode,struct fuse_file_info*fi){high_create_common(req,parent,name,mode,fi);}
static void high_mkdir(fuse_req_t req,fuse_ino_t parent,const char*name,mode_t mode){high_create_common(req,parent,name,mode,NULL);}

static void high_remove(fuse_req_t req,fuse_ino_t parent,const char*name,int directory){
	struct fuse*f=fuse_high_req(req);
	char path[1024];
	fuse_node*n;
	int r=fuse_path(f,parent,name,path,sizeof(path));
	n=r?NULL:fuse_node_find(f,path);
	if(!r&&n&&n->opens&&!f->cfg.hard_remove)
		r=(directory?f->op.rmdir:f->op.unlink)?fuse_hide(f,n):-ENOSYS;
	else if(!r&&n&&n->opens)r=-EBUSY;
	else if(!r)r=directory?(f->op.rmdir?f->op.rmdir(path):-ENOSYS):(f->op.unlink?f->op.unlink(path):-ENOSYS);
	if(!r&&n&&n->hidden)n->deleted=1,n->cleanup_pending=1;
	if(!r)for(fuse_node*n=f->nodes;n;n=n->next)if(!strcmp(n->path,path))n->deleted=1;
	fuse_reply_err(req,r<0?-r:0);
}
static void high_unlink(fuse_req_t req,fuse_ino_t parent,const char*name){high_remove(req,parent,name,0);}
static void high_rmdir(fuse_req_t req,fuse_ino_t parent,const char*name){high_remove(req,parent,name,1);}

typedef struct fuse_rename_path{
	struct fuse_rename_path*next;
	fuse_node*node;
	char*path;
}fuse_rename_path;

static int rename_paths(struct fuse*f,const char*from,const char*to,fuse_rename_path**changes){
	size_t length=strlen(from);
	for(fuse_node*n=f->nodes;n;n=n->next){
		if(n->deleted||strncmp(n->path,from,length)||(n->path[length]&&n->path[length]!='/'))continue;
		fuse_rename_path*change=malloc(sizeof(*change));
		if(!change)return -ENOMEM;
		size_t size=strlen(to)+strlen(n->path+length)+1;
		if(!(change->path=malloc(size))){free(change);return -ENOMEM;}
		snprintf(change->path,size,"%s%s",to,n->path+length);
		change->node=n;change->next=*changes;*changes=change;
	}
	return 0;
}

static void high_rename(fuse_req_t req,fuse_ino_t parent,const char*name,fuse_ino_t newparent,const char*newname,unsigned flags){
	struct fuse*f=fuse_high_req(req);
	char from[1024],to[1024];
	fuse_rename_path*changes=NULL;
	fuse_node*target=NULL;
	int r=fuse_path(f,parent,name,from,sizeof(from));
	if(!r)r=fuse_path(f,newparent,newname,to,sizeof(to));
	if(!r&&strcmp(from,to)){
		target=fuse_node_find(f,to);
		r=rename_paths(f,from,to,&changes);
		if(!r&&(flags&RENAME_EXCHANGE))r=rename_paths(f,to,from,&changes);
	}
	if(!r&&!flags&&target&&target->opens&&!f->cfg.hard_remove)
		r=(target->directory?f->op.rmdir:f->op.unlink)?fuse_hide(f,target):-ENOSYS;
	else if(!r&&!flags&&target&&target->opens)r=-EBUSY;
	if(!r)r=f->op.rename?f->op.rename(from,to,flags):-ENOSYS;
	if(!r&&strcmp(from,to)){
		if(target&&!(flags&RENAME_EXCHANGE))target->deleted=1,target->cleanup_pending=1;
		for(fuse_rename_path*change=changes;change;change=change->next){
			free(change->node->path);change->node->path=change->path;change->path=NULL;
		}
	}else if(r&&target&&target->hidden){
		int restore=fuse_restore(f,target,to);
		if(restore)r=restore;
	}
	while(changes){
		fuse_rename_path*next=changes->next;
		free(changes->path);free(changes);changes=next;
	}
	fuse_reply_err(req,r<0?-r:0);
}

static void high_statfs(fuse_req_t req,fuse_ino_t ino){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	struct statvfs st={.f_bsize=4096,.f_frsize=4096,.f_namemax=255};
	int r=n?(f->op.statfs?f->op.statfs(n->path,&st):0):-ESTALE;
	if(r)fuse_reply_err(req,-r);else fuse_reply_statfs(req,&st);
}

static void high_readlink(fuse_req_t req,fuse_ino_t ino){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	char buf[1024]={0};
	int r=n?(f->op.readlink?f->op.readlink(n->path,buf,sizeof(buf)):-ENOSYS):-ESTALE;
	if(r)fuse_reply_err(req,-r);else fuse_reply_readlink(req,buf);
}

static void high_access(fuse_req_t req,fuse_ino_t ino,int mask){
	struct fuse*f=fuse_high_req(req);
	fuse_node*n=fuse_node_id(f,ino);
	int r=n?(f->op.access?f->op.access(n->path,mask):0):-ESTALE;
	fuse_reply_err(req,r<0?-r:0);
}

static const struct fuse_lowlevel_ops high_ops={
	.init=high_init,.destroy=high_destroy,.lookup=high_lookup,.forget=high_forget,
	.getattr=high_getattr,.setattr=high_setattr,.open=high_open,.opendir=high_opendir,
	.read=high_read,.write=high_write,.release=high_release,.releasedir=high_releasedir,
	.flush=high_flush,.fsync=high_fsync,.fsyncdir=high_fsyncdir,.readdir=high_readdir,
	.create=high_create,.mkdir=high_mkdir,.unlink=high_unlink,.rmdir=high_rmdir,
	.rename=high_rename,.statfs=high_statfs,.readlink=high_readlink,.access=high_access,
};

struct fuse*fuse_new(struct fuse_args*args,const struct fuse_operations*op,size_t size,void*data){
	struct fuse*f=calloc(1,sizeof(*f));
	if(!f)return NULL;
	memcpy(&f->op,op,size<sizeof(f->op)?size:sizeof(f->op));
	f->data=data;f->next=1;
	if(!fuse_node_path(f,"/")||!(f->se=fuse_session_new(args,&high_ops,sizeof(high_ops),f))){fuse_destroy(f);return NULL;}
	f->cfg=f->se->config;
	return f;
}
int fuse_mount(struct fuse*f,const char*mountpoint){return fuse_session_mount(f->se,mountpoint);}
void fuse_unmount(struct fuse*f){fuse_session_unmount(f->se);}
int fuse_loop(struct fuse*f){return fuse_session_loop(f->se);}
void fuse_exit(struct fuse*f){fuse_session_exit(f->se);}
void fuse_destroy(struct fuse*f){
	if(!f)return;
	fuse_session_destroy(f->se);
	while(f->nodes){fuse_node*n=f->nodes;f->nodes=n->next;free(n->path);free(n);}
	free(f);
}

int fuse_main_real(int argc,char**argv,const struct fuse_operations*op,size_t size,void*data){
	struct fuse_args args=FUSE_ARGS_INIT(argc,argv);
	struct fuse_cmdline_opts opts={0};
	struct fuse*f;
	int r=1;
	if(fuse_parse_cmdline(&args,&opts))return 1;
	if(opts.show_help||opts.show_version){puts("AuxiliaryOS libfuse3 subset: [-f] [-s] [-o options] mountpoint");free(opts.mountpoint);return 0;}
	if(!opts.mountpoint)return 1;
	f=fuse_new(&args,op,size,data);
	if(f&&fuse_mount(f,opts.mountpoint)==0){
		if(!fuse_set_signal_handlers(f->se)){r=fuse_loop(f);fuse_remove_signal_handlers(f->se);}
		fuse_unmount(f);
	}
	fuse_destroy(f);free(opts.mountpoint);fuse_opt_free_args(&args);
	return r?1:0;
}
