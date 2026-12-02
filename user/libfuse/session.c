/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"private.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/uio.h>

static struct fuse_session*signal_session;

void fuse_stat_to_attr(const struct stat*st,fuse_attr*attr){
	*attr=(fuse_attr){.ino=st->st_ino,.size=st->st_size,.blocks=st->st_blocks,
		.atime=st->st_atim.tv_sec,.atimensec=st->st_atim.tv_nsec,
		.mtime=st->st_mtim.tv_sec,.mtimensec=st->st_mtim.tv_nsec,
		.ctime=st->st_ctim.tv_sec,.ctimensec=st->st_ctim.tv_nsec,
		.mode=st->st_mode,.nlink=st->st_nlink,.uid=st->st_uid,.gid=st->st_gid,
		.rdev=st->st_rdev,.blksize=st->st_blksize?:4096};
}

static void fuse_timeout(double timeout,uint64_t*sec,uint32_t*nsec){
	if(!(timeout>0)){*sec=0;*nsec=0;return;}
	if(timeout>UINT32_MAX)timeout=UINT32_MAX;
	*sec=(uint64_t)timeout;*nsec=(uint32_t)((timeout-*sec)*1000000000.0);
}

void fuse_entry_encode(const struct fuse_entry_param*entry,fuse_entry_out*out){
	memset(out,0,sizeof(*out));
	out->nodeid=entry->ino;out->generation=entry->generation;
	fuse_timeout(entry->entry_timeout,&out->entry_valid,&out->entry_valid_nsec);
	fuse_timeout(entry->attr_timeout,&out->attr_valid,&out->attr_valid_nsec);
	fuse_stat_to_attr(&entry->attr,&out->attr);
}

void fuse_reply_none(fuse_req_t req){
	fuse_req_t*at=&req->se->requests;
	while(*at&&*at!=req)at=&(*at)->next;
	if(*at)*at=req->next;
	free(req);
}

int fuse_send(fuse_req_t req,int error,const void*buf,size_t size){
	fuse_out_header header={.len=sizeof(header)+size,.error=-error,.unique=req->in.unique};
	struct iovec vec[2]={{.iov_base=&header,.iov_len=sizeof(header)},
		{.iov_base=(void*)buf,.iov_len=size}};
	ssize_t written;
	int r;
	if(error<0||error>4095||size>FUSE_BUFSIZE-sizeof(header)){
		fuse_reply_none(req);return -EINVAL;
	}
	do written=writev(req->se->fd,vec,size?2:1);while(written<0&&errno==EINTR);
	r=written<0?-errno:((size_t)written==header.len?0:-EIO);
	fuse_reply_none(req);
	return r;
}

void*fuse_req_userdata(fuse_req_t req){return req->se->userdata;}
const struct fuse_ctx*fuse_req_ctx(fuse_req_t req){return &req->ctx;}
int fuse_req_interrupted(fuse_req_t req){return req->interrupted;}
void fuse_req_interrupt_func(fuse_req_t req,void(*func)(fuse_req_t req,void*data),void*data){
	req->interrupt=func;req->interrupt_data=data;
	if(req->interrupted&&func)func(req,data);
}
int fuse_reply_err(fuse_req_t req,int error){return fuse_send(req,error,NULL,0);}
int fuse_reply_buf(fuse_req_t req,const char*buf,size_t size){return fuse_send(req,0,buf,size);}
int fuse_reply_readlink(fuse_req_t req,const char*link){return fuse_send(req,0,link,strlen(link));}

int fuse_reply_entry(fuse_req_t req,const struct fuse_entry_param*entry){
	fuse_entry_out out;
	fuse_entry_encode(entry,&out);
	return fuse_send(req,0,&out,sizeof(out));
}

int fuse_reply_attr(fuse_req_t req,const struct stat*attr,double timeout){
	fuse_attr_out out={0};
	fuse_timeout(timeout,&out.attr_valid,&out.attr_valid_nsec);
	fuse_stat_to_attr(attr,&out.attr);
	return fuse_send(req,0,&out,sizeof(out));
}

static fuse_open_out fuse_open_encode(const struct fuse_file_info*fi){
	return (fuse_open_out){.fh=fi->fh,
		.open_flags=(fi->direct_io?FOPEN_DIRECT_IO:0)|(fi->keep_cache?FOPEN_KEEP_CACHE:0)};
}

int fuse_reply_open(fuse_req_t req,const struct fuse_file_info*fi){
	fuse_open_out out=fuse_open_encode(fi);
	return fuse_send(req,0,&out,sizeof(out));
}

int fuse_reply_create(fuse_req_t req,const struct fuse_entry_param*entry,const struct fuse_file_info*fi){
	struct{fuse_entry_out entry;fuse_open_out open;}out;
	fuse_entry_encode(entry,&out.entry);out.open=fuse_open_encode(fi);
	return fuse_send(req,0,&out,sizeof(out));
}

int fuse_reply_write(fuse_req_t req,size_t count){
	fuse_write_out out={.size=count};
	return fuse_send(req,0,&out,sizeof(out));
}

int fuse_reply_statfs(fuse_req_t req,const struct statvfs*st){
	fuse_statfs_out out={.st={.blocks=st->f_blocks,.bfree=st->f_bfree,.bavail=st->f_bavail,
		.files=st->f_files,.ffree=st->f_ffree,.bsize=st->f_bsize,.frsize=st->f_frsize,.namelen=st->f_namemax}};
	return fuse_send(req,0,&out,sizeof(out));
}

size_t fuse_add_direntry(fuse_req_t req,char*buf,size_t size,const char*name,const struct stat*st,off_t off){
	size_t length=strlen(name),needed=FUSE_REC_ALIGN(FUSE_NAME_OFFSET+length);
	fuse_dirent*entry=(void*)buf;
	(void)req;
	if(buf&&size>=needed){
		memset(buf,0,needed);
		entry->ino=st?st->st_ino:0;entry->off=off;entry->namelen=length;
		entry->type=st?(st->st_mode&S_IFMT)>>12:0;
		memcpy(entry->name,name,length);
	}
	return needed;
}

size_t fuse_add_direntry_plus(fuse_req_t req,char*buf,size_t size,const char*name,
	const struct fuse_entry_param*entry,off_t off
){
	size_t needed=sizeof(fuse_entry_out)+fuse_add_direntry(req,NULL,0,name,&entry->attr,off);
	if(buf&&size>=needed){
		fuse_entry_encode(entry,(void*)buf);
		fuse_add_direntry(req,buf+sizeof(fuse_entry_out),size-sizeof(fuse_entry_out),name,&entry->attr,off);
	}
	return needed;
}

struct fuse_session*fuse_session_new(struct fuse_args*args,const struct fuse_lowlevel_ops*op,size_t size,void*data){
	struct fuse_session*se=calloc(1,sizeof(*se));
	if(!se)return NULL;
	se->fd=-1;se->userdata=data;
	memcpy(&se->op,op,size<sizeof(se->op)?size:sizeof(se->op));
	int r=fuse_session_options(se,args);
	if(r){free(se);errno=r;return NULL;}
	return se;
}

int fuse_session_mount(struct fuse_session*se,const char*mountpoint){
	char options[1280];
	if(se->fd>=0){errno=EBUSY;return -1;}
	if(!(se->mountpoint=strdup(mountpoint)))return -1;
	se->fd=open("/dev/fuse",O_RDWR|O_CLOEXEC);
	if(se->fd<0)goto fail;
	snprintf(options,sizeof(options),"fd=%d,rootmode=40000,user_id=%u,group_id=%u%s%s",
		se->fd,(unsigned)getuid(),(unsigned)getgid(),se->options[0]?",":"",se->options);
	if(mount(se->source,mountpoint,se->type,se->mount_flags,options)<0){
		int error=errno;close(se->fd);se->fd=-1;errno=error;goto fail;
	}
	return 0;
fail:
	free(se->mountpoint);se->mountpoint=NULL;
	return -1;
}

void fuse_session_unmount(struct fuse_session*se){
	/* Closing first also makes unmount usable after the event loop exits. */
	if(se->fd>=0){close(se->fd);se->fd=-1;}
	if(se->mountpoint){umount(se->mountpoint);free(se->mountpoint);se->mountpoint=NULL;}
}

void fuse_session_destroy(struct fuse_session*se){
	if(!se)return;
	if(se->fd>=0)close(se->fd);
	if(!se->destroyed&&se->op.destroy)se->op.destroy(se->userdata);
	while(se->requests)fuse_reply_none(se->requests);
	free(se->mountpoint);free(se);
}

void fuse_session_exit(struct fuse_session*se){se->exited=1;}
int fuse_session_exited(struct fuse_session*se){return se->exited;}
int fuse_session_fd(struct fuse_session*se){return se->fd;}

int fuse_session_receive_buf(struct fuse_session*se,struct fuse_buf*buf){
	ssize_t size;
	if(!buf->mem&&!(buf->mem=malloc(FUSE_BUFSIZE)))return -ENOMEM;
	size=read(se->fd,buf->mem,FUSE_BUFSIZE);
	if(size<0)return -errno;
	buf->size=size;buf->flags=0;
	return size;
}

static size_t fuse_input_size(uint32_t opcode){
	switch(opcode){
		case FUSE_INIT:return 16;
		case FUSE_GETATTR:return sizeof(fuse_getattr_in);
		case FUSE_SETATTR:return sizeof(fuse_setattr_in);
		case FUSE_FORGET:return sizeof(fuse_forget_in);
		case FUSE_OPEN:case FUSE_OPENDIR:return sizeof(fuse_open_in);
		case FUSE_READ:case FUSE_READDIR:case FUSE_READDIRPLUS:return sizeof(fuse_read_in);
		case FUSE_WRITE:return sizeof(fuse_write_in);
		case FUSE_RELEASE:case FUSE_RELEASEDIR:return sizeof(fuse_release_in);
		case FUSE_FLUSH:return sizeof(fuse_flush_in);
		case FUSE_FSYNC:case FUSE_FSYNCDIR:return sizeof(fuse_fsync_in);
		case FUSE_CREATE:return sizeof(fuse_create_in)+1;
		case FUSE_MKDIR:return sizeof(fuse_mkdir_in)+1;
		case FUSE_RENAME:return sizeof(fuse_rename_in)+2;
		case FUSE_RENAME2:return sizeof(fuse_rename2_in)+2;
		case FUSE_LOOKUP:case FUSE_UNLINK:case FUSE_RMDIR:return 1;
		case FUSE_INTERRUPT:return sizeof(fuse_interrupt_in);
		case FUSE_ACCESS:return sizeof(fuse_access_in);
		default:return 0;
	}
}

void fuse_session_process_buf(struct fuse_session*se,const struct fuse_buf*buffer){
	const fuse_in_header*in=buffer->mem;
	const char*body=(const char*)in+sizeof(*in),*name=NULL;
	struct fuse_file_info fi={0};
	fuse_req_t req;
	size_t length;
	if(buffer->size<sizeof(*in)||in->len!=buffer->size)return;
	length=buffer->size-sizeof(*in);
	if(!(req=calloc(1,sizeof(*req)))){
		if(in->opcode!=FUSE_FORGET){
			fuse_out_header out={.len=sizeof(out),.error=-ENOMEM,.unique=in->unique};
			ssize_t size;
			do size=write(se->fd,&out,sizeof(out));while(size<0&&errno==EINTR);
			if(size!=sizeof(out)){
				if(se->fd>=0)close(se->fd);
				se->fd=-1;se->exited=1;
			}
		}
		return;
	}
	req->se=se;req->in=*in;req->ctx=(struct fuse_ctx){.uid=in->uid,.gid=in->gid,.pid=in->pid};
	req->next=se->requests;se->requests=req;
	if(length<fuse_input_size(in->opcode)){fuse_reply_err(req,EPROTO);return;}
	switch(in->opcode){
		case FUSE_LOOKUP:case FUSE_UNLINK:case FUSE_RMDIR:name=body;break;
		case FUSE_MKDIR:name=body+sizeof(fuse_mkdir_in);break;
		case FUSE_CREATE:name=body+sizeof(fuse_create_in);break;
		case FUSE_RENAME:name=body+sizeof(fuse_rename_in);break;
		case FUSE_RENAME2:name=body+sizeof(fuse_rename2_in);break;
		default:break;
	}
	if(name&&!memchr(name,0,length-(size_t)(name-body))){fuse_reply_err(req,EPROTO);return;}
	switch(in->opcode){
		case FUSE_INIT:{
			const fuse_init_in*init=(const void*)body;
			struct fuse_conn_info conn={.proto_major=7,.proto_minor=31,.max_write=61440,.max_read=61440,
				.max_readahead=init->max_readahead,.capable=init->flags,.want=FUSE_ASYNC_READ};
			fuse_init_out out={.major=7,.minor=31};
			if(init->major!=7){fuse_send(req,0,&out,8);return;}
			if(se->op.init)se->op.init(se->userdata,&conn);
			out.max_readahead=conn.max_readahead;out.max_write=conn.max_write;
			out.flags=(conn.want&init->flags)|FUSE_BIG_WRITES;
			out.time_gran=1;out.max_background=16;out.congestion_threshold=12;
			fuse_send(req,0,&out,sizeof(out));return;
		}
		case FUSE_DESTROY:
			if(se->op.destroy)se->op.destroy(se->userdata);
			se->destroyed=1;fuse_reply_err(req,0);return;
		case FUSE_INTERRUPT:{
			uint64_t unique=((const fuse_interrupt_in*)body)->unique;
			for(fuse_req_t cur=se->requests;cur;cur=cur->next)
				if(cur->in.unique==unique){
					cur->interrupted=1;
					if(cur->interrupt)cur->interrupt(cur,cur->interrupt_data);
					fuse_reply_none(req);return;
				}
			fuse_reply_err(req,EAGAIN);return;
		}
		case FUSE_ACCESS:
			if(se->op.access){se->op.access(req,in->nodeid,((const fuse_access_in*)body)->mask);return;}break;
		case FUSE_LOOKUP:if(se->op.lookup){se->op.lookup(req,in->nodeid,name);return;}break;
		case FUSE_FORGET:
			if(se->op.forget)se->op.forget(req,in->nodeid,((const fuse_forget_in*)body)->nlookup);
			else fuse_reply_none(req);
			return;
		case FUSE_GETATTR:
			fi.fh=((const fuse_getattr_in*)body)->fh;
			if(se->op.getattr){se->op.getattr(req,in->nodeid,((const fuse_getattr_in*)body)->getattr_flags&FUSE_GETATTR_FH?&fi:NULL);return;}
			break;
		case FUSE_SETATTR:{
			const fuse_setattr_in*attr=(const void*)body;
			struct stat st={.st_mode=attr->mode,.st_uid=attr->uid,.st_gid=attr->gid,.st_size=attr->size,
				.st_atim={.tv_sec=attr->atime,.tv_nsec=attr->atimensec},
				.st_mtim={.tv_sec=attr->mtime,.tv_nsec=attr->mtimensec}};
			fi.fh=attr->fh;
			unsigned mask=attr->valid&(FUSE_SET_ATTR_MODE|FUSE_SET_ATTR_UID|FUSE_SET_ATTR_GID|
				FUSE_SET_ATTR_SIZE|FUSE_SET_ATTR_ATIME|FUSE_SET_ATTR_MTIME|
				FUSE_SET_ATTR_ATIME_NOW|FUSE_SET_ATTR_MTIME_NOW);
			if(se->op.setattr){se->op.setattr(req,in->nodeid,&st,mask,
				attr->valid&FATTR_FH?&fi:NULL);return;}break;
		}
		case FUSE_OPEN:case FUSE_OPENDIR:
			fi.flags=((const fuse_open_in*)body)->flags;
			if(in->opcode==FUSE_OPEN&&se->op.open){se->op.open(req,in->nodeid,&fi);return;}
			if(in->opcode==FUSE_OPENDIR&&se->op.opendir){se->op.opendir(req,in->nodeid,&fi);return;}
			fuse_reply_open(req,&fi);return;
		case FUSE_READ:case FUSE_READDIR:case FUSE_READDIRPLUS:{
			const fuse_read_in*read=(const void*)body;
			fi.fh=read->fh;fi.flags=read->flags;
			if(in->opcode==FUSE_READ&&se->op.read){se->op.read(req,in->nodeid,read->size,read->offset,&fi);return;}
			if(in->opcode==FUSE_READDIR&&se->op.readdir){se->op.readdir(req,in->nodeid,read->size,read->offset,&fi);return;}
			if(in->opcode==FUSE_READDIRPLUS&&se->op.readdirplus){se->op.readdirplus(req,in->nodeid,read->size,read->offset,&fi);return;}
			break;
		}
		case FUSE_WRITE:{
			const fuse_write_in*write=(const void*)body;
			fi.fh=write->fh;fi.flags=write->flags;
			if(write->size>length-sizeof(*write)){fuse_reply_err(req,EPROTO);return;}
			if(se->op.write){se->op.write(req,in->nodeid,body+sizeof(*write),write->size,write->offset,&fi);return;}
			break;
		}
		case FUSE_RELEASE:case FUSE_RELEASEDIR:
			fi.fh=((const fuse_release_in*)body)->fh;fi.flags=((const fuse_release_in*)body)->flags;
			if(in->opcode==FUSE_RELEASE&&se->op.release){se->op.release(req,in->nodeid,&fi);return;}
			if(in->opcode==FUSE_RELEASEDIR&&se->op.releasedir){se->op.releasedir(req,in->nodeid,&fi);return;}
			fuse_reply_err(req,0);return;
		case FUSE_FLUSH:
			fi.fh=((const fuse_flush_in*)body)->fh;
			if(se->op.flush){se->op.flush(req,in->nodeid,&fi);return;}
			fuse_reply_err(req,0);return;
		case FUSE_FSYNC:case FUSE_FSYNCDIR:{
			const fuse_fsync_in*sync=(const void*)body;
			fi.fh=sync->fh;
			if(in->opcode==FUSE_FSYNC&&se->op.fsync){se->op.fsync(req,in->nodeid,sync->fsync_flags&1,&fi);return;}
			if(in->opcode==FUSE_FSYNCDIR&&se->op.fsyncdir){se->op.fsyncdir(req,in->nodeid,sync->fsync_flags&1,&fi);return;}
			fuse_reply_err(req,0);return;
		}
		case FUSE_CREATE:
			fi.flags=((const fuse_create_in*)body)->flags;
			req->ctx.umask=((const fuse_create_in*)body)->umask;
			if(se->op.create){se->op.create(req,in->nodeid,name,((const fuse_create_in*)body)->mode,&fi);return;}break;
		case FUSE_MKDIR:
			req->ctx.umask=((const fuse_mkdir_in*)body)->umask;
			if(se->op.mkdir){se->op.mkdir(req,in->nodeid,name,((const fuse_mkdir_in*)body)->mode);return;}break;
		case FUSE_UNLINK:if(se->op.unlink){se->op.unlink(req,in->nodeid,name);return;}break;
		case FUSE_RMDIR:if(se->op.rmdir){se->op.rmdir(req,in->nodeid,name);return;}break;
		case FUSE_RENAME:case FUSE_RENAME2:{
			const char*newname=name+strlen(name)+1;
			bool v2=in->opcode==FUSE_RENAME2;
			uint64_t newdir=v2?((const fuse_rename2_in*)body)->newdir:((const fuse_rename_in*)body)->newdir;
			unsigned flags=v2?((const fuse_rename2_in*)body)->flags:0;
			if(!memchr(newname,0,length-(size_t)(newname-body))){fuse_reply_err(req,EPROTO);return;}
			if(se->op.rename){se->op.rename(req,in->nodeid,name,newdir,newname,flags);return;}break;
		}
		case FUSE_READLINK:if(se->op.readlink){se->op.readlink(req,in->nodeid);return;}break;
		case FUSE_STATFS:if(se->op.statfs){se->op.statfs(req,in->nodeid);return;}break;
		default:break;
	}
	fuse_reply_err(req,ENOSYS);
}

int fuse_session_loop(struct fuse_session*se){
	struct fuse_buf buf={0};
	int r=0;
	while(!se->exited){
		r=fuse_session_receive_buf(se,&buf);
		if(r==-EINTR)continue;
		if(r==-ENODEV||r==0){se->exited=1;r=0;break;}
		if(r<0)break;
		fuse_session_process_buf(se,&buf);
	}
	free(buf.mem);
	return r<0?r:0;
}

static void fuse_signal(int sig){(void)sig;if(signal_session)fuse_session_exit(signal_session);}
int fuse_set_signal_handlers(struct fuse_session*se){
	struct sigaction action={.sa_handler=fuse_signal};
	signal_session=se;
	sigemptyset(&action.sa_mask);
	return sigaction(SIGINT,&action,NULL)||sigaction(SIGTERM,&action,NULL)||sigaction(SIGHUP,&action,NULL)?-1:0;
}
void fuse_remove_signal_handlers(struct fuse_session*se){
	if(signal_session==se){signal_session=NULL;signal(SIGINT,SIG_DFL);signal(SIGTERM,SIG_DFL);signal(SIGHUP,SIG_DFL);}
}
