/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Linux /dev/fuse records, with connection-owned request storage. */
#define TAG "fuse"
#include"fuse-private.h"
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/sysfs.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/signal.h>
#include<kernel/task/wait-event.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>

#define FUSE_MAX_PENDING 1024U

typedef struct fuse_request{
	struct fuse_request*next;
	void*in;
	void*out;
	size_t capacity;
	size_t used;
	completion done;
	int status;
	bool sent;
	bool finished;
	bool no_reply;
	bool background;
	bool interrupt_requested;
	uint64_t interrupt_unique;
	bool interrupt_pending;
	bool interrupt_sent;
}fuse_request;

typedef struct fuse_connection{
	fuse_transport core;
	struct fuse_connection*next;
	spinlock lock;
	wait_queue readable;
	wait_queue writable;
	fuse_request*requests;
	fuse_super*super;
	unsigned refs;
	unsigned pending;
	uint64_t id;
	uint32_t owner_uid;
	uint32_t max_background;
	uint32_t congestion_threshold;
	char mountpoint[FILE_PATH_MAX];
	void*ipcbus;
	bool aborted;
	bool mounted;
	bool no_interrupt;
}fuse_connection;

static spinlock connections_lock=spinlock_initiator;
static fuse_connection*connections;
static uint64_t next_connection=1;
static const file_operations fuse_dev_ops;

static void fuse_request_free(fuse_request*req){
	free(req->in);free(req->out);free(req);
}

static void fuse_unlink(fuse_connection*c,fuse_request*req){
	fuse_request**at=&c->requests;
	while(*at&&*at!=req)at=&(*at)->next;
	if(*at){*at=req->next;c->pending--;}
}

static void fuse_abort(fuse_connection*c){
	fuse_request**at;
	spinlock_lock(&c->lock);
	c->aborted=true;
	at=&c->requests;
	while(*at){
		fuse_request*req=*at;
		if(req->no_reply||req->background){
			*at=req->next;c->pending--;fuse_request_free(req);continue;
		}
		if(!req->finished){
			req->status=ENOTCONN;
			req->finished=true;
			complete_all(&req->done);
		}
		at=&req->next;
	}
	spinlock_unlock(&c->lock);
	wait_queue_wake_all(&c->readable);wait_queue_wake_all(&c->writable);
	fuse_ipcbus_connection_notify(&c->ipcbus);
}

static void fuse_connection_put(fuse_transport*core){
	fuse_connection*c=core->private,**at;
	bool release;
	spinlock_lock(&connections_lock);
	release=!--c->refs;
	if(release){
		for(at=&connections;*at&&*at!=c;at=&(*at)->next);
		if(*at)*at=c->next;
	}
	spinlock_unlock(&connections_lock);
	if(release){fuse_ipcbus_connection_remove(&c->ipcbus);fuse_abort(c);free(c);}
}

static void fuse_dev_disconnect(fuse_transport*core){fuse_abort(core->private);}

static fuse_request*fuse_request_new(const void*in,size_t size,size_t capacity,bool no_reply){
	fuse_request*req=zalloc(sizeof(*req));
	if(!req)return NULL;
	req->in=malloc(size);
	req->out=capacity?malloc(capacity):NULL;
	if(!req->in||(capacity&&!req->out)){fuse_request_free(req);return NULL;}
	memcpy(req->in,in,size);
	req->capacity=capacity;
	req->no_reply=no_reply;
	completion_init(&req->done,"fuse-reply");
	return req;
}

static bool fuse_space(fuse_connection*c){
	bool ready;
	spinlock_lock(&c->lock);
	ready=c->aborted||c->pending<c->congestion_threshold;
	spinlock_unlock(&c->lock);
	return ready;
}

static int fuse_enqueue(fuse_connection*c,fuse_request*req){
	fuse_request**at;
	task*t=task_current();
	for(;;){
		spinlock_lock(&c->lock);
		if(c->aborted){
			spinlock_unlock(&c->lock);
			return ENOTCONN;
		}
		if(c->pending<c->max_background||fuse_force(((fuse_in_header*)req->in)->opcode)){
			for(at=&c->requests;*at;at=&(*at)->next);
			*at=req;c->pending++;
			spinlock_unlock(&c->lock);
			wait_queue_wake_all(&c->readable);
			return 0;
		}
		spinlock_unlock(&c->lock);
		int r=wait_event(&c->writable,fuse_space(c));
		if(r&&(r!=EINTR||!t||signal_pending_effective(t)))return r;
	}
}

static int fuse_dev_forget(fuse_super*super,const void*in,size_t size){
	fuse_connection*c=super->transport->private;
	fuse_request*req=fuse_request_new(in,size,0,true);
	int r;
	if(!req)return ENOMEM;
	r=fuse_enqueue(c,req);
	if(r)fuse_request_free(req);
	return r;
}

static int fuse_dev_background(fuse_super*super,const void*in,size_t size){
	fuse_connection*c=super->transport->private;
	fuse_request*req=fuse_request_new(in,size,sizeof(fuse_out_header),false);
	int r;
	if(!req)return ENOMEM;
	req->background=true;
	r=fuse_enqueue(c,req);
	if(r)fuse_request_free(req);
	return r;
}

static int fuse_dev_rpc(fuse_super*super,const void*in,size_t size,
	void*out,size_t capacity,size_t*used
){
	fuse_connection*c=super->transport->private;
	fuse_request*req=fuse_request_new(in,size,capacity,false);
	const fuse_in_header*header=in;
	task*t=task_current();
	bool force=fuse_force(header->opcode),removed=false;
	int r;
	if(!req)return ENOMEM;
	c->super=super;
	if((r=fuse_enqueue(c,req))){fuse_request_free(req);return r;}
	if(force&&header->opcode!=FUSE_FLUSH)r=wait_for_completion_uninterruptible(&req->done);
	else for(;;){
		r=req->interrupt_requested?wait_for_completion_killable(&req->done):wait_for_completion(&req->done);
		if(r!=EINTR)break;
		if(!t||!signal_pending_effective(t))continue;
		spinlock_lock(&c->lock);
		if(req->finished){spinlock_unlock(&c->lock);break;}
		if(!force&&!req->sent&&signal_pending_fatal(t)){
			r=EINTR;fuse_unlink(c,req);removed=true;
			spinlock_unlock(&c->lock);
			wait_queue_wake_all(&c->writable);
			break;
		}
		req->interrupt_requested=true;
		if(req->sent&&!c->no_interrupt){
			req->interrupt_unique=fuse_next_unique(super);
			req->interrupt_pending=true;
		}
		bool sent=req->sent||force;
		spinlock_unlock(&c->lock);
		wait_queue_wake_all(&c->readable);
		if(sent){r=wait_for_completion_uninterruptible(&req->done);break;}
	}
	spinlock_lock(&c->lock);
	if(req->finished){
		r=req->status;
		if(!r){memcpy(out,req->out,req->used);if(used)*used=req->used;}
	}
	if(!removed)fuse_unlink(c,req);
	spinlock_unlock(&c->lock);
	if(!removed)wait_queue_wake_all(&c->writable);
	fuse_request_free(req);
	return r;
}

static int fuse_dev_open(file*fo,void*data){
	fuse_connection*c=zalloc(sizeof(*c));
	(void)data;
	if(!c)return ENOMEM;
	c->core=(fuse_transport){.rpc=fuse_dev_rpc,.forget=fuse_dev_forget,.background=fuse_dev_background,
		.put=fuse_connection_put,.disconnect=fuse_dev_disconnect,.private=c};
	c->refs=1;
	c->owner_uid=task_current()?task_current()->uid:0;
	c->max_background=FUSE_MAX_PENDING;
	c->congestion_threshold=FUSE_MAX_PENDING*3U/4U;
	spinlock_init(&c->lock);
	c->readable=wait_queue_initiator("fuse-read");
	c->writable=wait_queue_initiator("fuse-space");
	spinlock_lock(&connections_lock);
	c->id=next_connection++;
	c->next=connections;connections=c;
	spinlock_unlock(&connections_lock);
	fo->private=c;
	fuse_ipcbus_connection_add(&c->ipcbus,c->id,c->owner_uid);
	return 0;
}

static fuse_connection*fuse_connection_ref(uint64_t id){
	fuse_connection*c;
	spinlock_lock(&connections_lock);
	for(c=connections;c&&c->id!=id;c=c->next);
	if(c)c->refs++;
	spinlock_unlock(&connections_lock);
	return c;
}

size_t fuse_connection_inventory(fuse_connection_info*info,size_t capacity){
	size_t count=0;
	spinlock_lock(&connections_lock);
	for(fuse_connection*c=connections;c;c=c->next){
		if(count<capacity){
			info[count]=(fuse_connection_info){
				.id=c->id,
				.owner_uid=c->owner_uid,
				.pending=c->pending,
				.max_background=c->max_background,
				.congestion_threshold=c->congestion_threshold,
				.connected=!c->aborted,
				.aborted=c->aborted,
				.mounted=c->mounted,
			};
		}
		count++;
	}
	spinlock_unlock(&connections_lock);
	return count;
}

int fuse_connection_info_get(uint64_t id,fuse_connection_info*info){
	fuse_connection*c;
	if(!info)return EINVAL;
	if(!(c=fuse_connection_ref(id)))return ENOENT;
	spinlock_lock(&c->lock);
	*info=(fuse_connection_info){
		.id=c->id,
		.owner_uid=c->owner_uid,
		.pending=c->pending,
		.max_background=c->max_background,
		.congestion_threshold=c->congestion_threshold,
		.connected=!c->aborted,
		.aborted=c->aborted,
		.mounted=c->mounted,
	};
	spinlock_unlock(&c->lock);
	fuse_connection_put(&c->core);
	return 0;
}

int fuse_connection_abort_by_id(uint64_t id){
	fuse_connection*c=fuse_connection_ref(id);
	if(!c)return ENOENT;
	fuse_abort(c);
	fuse_connection_put(&c->core);
	return 0;
}

int fuse_connection_limits_get(uint64_t id,uint32_t*max_background,
	uint32_t*threshold){
	fuse_connection*c;
	if(!max_background||!threshold)return EINVAL;
	if(!(c=fuse_connection_ref(id)))return ENOENT;
	spinlock_lock(&c->lock);
	*max_background=c->max_background;
	*threshold=c->congestion_threshold;
	spinlock_unlock(&c->lock);
	fuse_connection_put(&c->core);
	return 0;
}

int fuse_connection_limits_set(uint64_t id,uint32_t max_background,
	uint32_t threshold){
	fuse_connection*c;
	if(!max_background||max_background>FUSE_MAX_PENDING||
	   threshold>max_background)return EINVAL;
	if(!(c=fuse_connection_ref(id)))return ENOENT;
	spinlock_lock(&c->lock);
	if(c->aborted){
		spinlock_unlock(&c->lock);
		fuse_connection_put(&c->core);
		return ENOTCONN;
	}
	c->max_background=max_background;
	c->congestion_threshold=threshold;
	spinlock_unlock(&c->lock);
	wait_queue_wake_all(&c->writable);
	fuse_ipcbus_connection_notify(&c->ipcbus);
	fuse_connection_put(&c->core);
	return 0;
}

void fuse_dev_set_mountpoint(fuse_transport*transport,const char*path){
	fuse_connection*c;
	if(!transport||!(c=transport->private))return;
	spinlock_lock(&c->lock);
	if(path)strlcpy(c->mountpoint,path,sizeof(c->mountpoint));
	else c->mountpoint[0]=0;
	spinlock_unlock(&c->lock);
}

size_t fuse_connection_mountpoint(uint64_t id,char*buf,size_t cap){
	fuse_connection*c=fuse_connection_ref(id);
	size_t length=0;
	if(!c)return 0;
	spinlock_lock(&c->lock);
	if(c->mounted&&c->mountpoint[0]){
		length=strlen(c->mountpoint);
		if(buf&&cap){
			if(length>=cap)length=cap-1;
			memcpy(buf,c->mountpoint,length);
			buf[length]=0;
		}
	}
	spinlock_unlock(&c->lock);
	fuse_connection_put(&c->core);
	return length;
}

static int fuse_dev_close(file*fo){
	fuse_connection*c=fo->private;
	fo->private=NULL;
	if(c){
		fuse_abort(c);
		fuse_connection_put(&c->core);
	}
	return 0;
}

static bool fuse_readable(fuse_connection*c){
	bool ready;
	spinlock_lock(&c->lock);
	ready=c->aborted;
	for(fuse_request*req=c->requests;req&&!ready;req=req->next)
		ready=!req->sent||(!req->finished&&req->interrupt_pending);
	spinlock_unlock(&c->lock);
	return ready;
}

static int fuse_dev_read(
	file*fo,void*buffer,size_t size,size_t*done,off_t*pos
){
	fuse_connection*c=fo->private;
	int r;
	(void)pos;
	*done=0;
	for(;;){
		spinlock_lock(&c->lock);
		if(c->aborted){spinlock_unlock(&c->lock);return ENODEV;}
		for(fuse_request*req=c->requests;req;req=req->next){
			if(req->finished||!req->interrupt_pending)continue;
			struct{fuse_in_header header;fuse_interrupt_in body;}interrupt={
				.header={.len=sizeof(interrupt),.opcode=FUSE_INTERRUPT,.unique=req->interrupt_unique},
				.body={.unique=((fuse_in_header*)req->in)->unique}};
			if(size<sizeof(interrupt)){spinlock_unlock(&c->lock);return EINVAL;}
			memcpy(buffer,&interrupt,sizeof(interrupt));*done=sizeof(interrupt);
			req->interrupt_pending=false;req->interrupt_sent=true;
			spinlock_unlock(&c->lock);return 0;
		}
		for(fuse_request*req=c->requests;req;req=req->next){
			fuse_in_header*in=req->in;
			if(req->sent)continue;
			if(size<in->len){spinlock_unlock(&c->lock);return EINVAL;}
			memcpy(buffer,in,in->len);*done=in->len;req->sent=true;
			bool interrupted=req->interrupt_requested&&!c->no_interrupt;
			if(interrupted){
				req->interrupt_unique=fuse_next_unique(c->super);
				req->interrupt_pending=true;
			}
			bool no_reply=req->no_reply;
			if(no_reply){fuse_unlink(c,req);fuse_request_free(req);}
			spinlock_unlock(&c->lock);
			if(no_reply||interrupted)wait_queue_wake_all(&c->writable);
			if(interrupted)wait_queue_wake_all(&c->readable);
			return 0;
		}
		spinlock_unlock(&c->lock);
		if(has_bit(fo->flags,FILE_NONBLOCK))return EAGAIN;
		if((r=wait_event(&c->readable,fuse_readable(c))))return r;
	}
}

static int fuse_dev_write(
	file*fo,const void*buffer,size_t size,size_t*done,off_t*pos
){
	fuse_connection*c=fo->private;
	const fuse_out_header*out=buffer;
	fuse_request*req;
	(void)pos;
	*done=0;
	if(size<sizeof(*out)||size>FUSE_MAX_REQUEST||out->len!=size||
		out->error>0||out->error<-4095||(out->error&&size!=sizeof(*out)))return EINVAL;
	if(!out->unique)return ENOSYS;
	spinlock_lock(&c->lock);
	if(c->aborted){spinlock_unlock(&c->lock);return ENOENT;}
	for(req=c->requests;req;req=req->next){
		if(req->finished||!req->interrupt_sent||out->unique!=req->interrupt_unique)continue;
		if(size!=sizeof(*out)){spinlock_unlock(&c->lock);return EINVAL;}
		req->interrupt_sent=false;
		if(out->error==-ENOSYS)c->no_interrupt=true;
		else if(out->error==-EAGAIN)req->interrupt_pending=true;
		spinlock_unlock(&c->lock);
		wait_queue_wake_all(&c->readable);*done=size;return 0;
	}
	for(req=c->requests;req;req=req->next)
		if(((fuse_in_header*)req->in)->unique==out->unique)break;
	if(!req||!req->sent||req->finished){spinlock_unlock(&c->lock);return ENOENT;}
	if(size>req->capacity){
		req->status=EPROTO;
		req->finished=true;
		if(req->background){
			fuse_unlink(c,req);fuse_request_free(req);
		}else complete_all(&req->done);
		spinlock_unlock(&c->lock);
		wait_queue_wake_all(&c->writable);
		return EPROTO;
	}
	memcpy(req->out,buffer,size);req->used=size;req->finished=true;
	if(req->background){
		fuse_unlink(c,req);fuse_request_free(req);
	}else complete_all(&req->done);
	spinlock_unlock(&c->lock);
	wait_queue_wake_all(&c->writable);
	*done=size;
	return 0;
}

static uint32_t fuse_dev_poll(file*fo,poll_table*table){
	fuse_connection*c=fo->private;
	poll_wait(fo,&c->readable,table);
	if(__atomic_load_n(&c->aborted,__ATOMIC_ACQUIRE))return POLLERR|POLLHUP;
	return POLLOUT|(fuse_readable(c)?POLLIN:0);
}

static int fuse_dev_read_user(file*fo,struct mm_struct*mm,uintn_t buffer,size_t size,size_t*done){
	void*data=malloc(MIN(size,(size_t)FUSE_MAX_REQUEST));
	int r;
	*done=0;
	if(!data)return ENOMEM;
	r=fuse_dev_read(fo,data,MIN(size,(size_t)FUSE_MAX_REQUEST),done,NULL);
	if(!r&&mm_copy_to_user(mm,buffer,data,*done)){
		*done=0;r=EFAULT;fuse_abort(fo->private);
	}
	free(data);
	return r;
}

static int fuse_dev_write_user(file*fo,struct mm_struct*mm,uintn_t buffer,size_t size,size_t*done){
	void*data;
	int r;
	*done=0;
	if(size>FUSE_MAX_REQUEST)return EINVAL;
	if(!(data=malloc(size)))return ENOMEM;
	r=mm_copy_from_user(mm,data,buffer,size)?EFAULT:fuse_dev_write(fo,data,size,done,NULL);
	free(data);
	return r;
}

static int fuse_dev_writev_user(file*fo,struct mm_struct*mm,uintn_t vec,size_t count,size_t*done){
	struct{uintn_t base,len;}iov;
	uint8_t*data=malloc(FUSE_MAX_REQUEST);
	size_t used=0;
	int r=0;
	*done=0;
	if(!data)return ENOMEM;
	for(size_t i=0;i<count;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov))){r=EFAULT;break;}
		if(iov.len>FUSE_MAX_REQUEST-used){r=EINVAL;break;}
		if(iov.len&&mm_copy_from_user(mm,data+used,iov.base,iov.len)){r=EFAULT;break;}
		used+=iov.len;
	}
		if(!r)r=fuse_dev_write(fo,data,used,done,NULL);
	free(data);
	return r;
}

static const file_operations fuse_dev_ops={.open=fuse_dev_open,.close=fuse_dev_close,
	.read=fuse_dev_read,.write=fuse_dev_write,.poll=fuse_dev_poll,
	.read_user=fuse_dev_read_user,.write_user=fuse_dev_write_user,.writev_user=fuse_dev_writev_user};

int fuse_dev_connect(file*fo,fuse_transport**out){
	fuse_connection*c;
	int r=0;
	if(fo->ops!=&fuse_dev_ops||!(c=fo->private))return EINVAL;
	spinlock_lock(&c->lock);
	if(c->aborted)r=ENOTCONN;
	else if(c->mounted)r=EBUSY;
	else{
		c->mounted=true;
		spinlock_lock(&connections_lock);c->refs++;spinlock_unlock(&connections_lock);
		*out=&c->core;
	}
	spinlock_unlock(&c->lock);
	return r;
}

int fuse_dev_mount(filesystem*fs,fuse_super*super){
	char options[FILE_PATH_MAX],*save=NULL,*token;
	unsigned seen=0;
	int fd=-1,r=0;
	file*fo;
	strlcpy(options,fs->mount_options,sizeof(options));
	super->local=true;
	for(token=strtok_r(options,",",&save);token;token=strtok_r(NULL,",",&save)){
		char*value=strchr(token,'='),*end;
		unsigned long number=0;
		if(value){
			*value++=0;
			if(!*value||*value=='-'||*value=='+')return EINVAL;
			errno=0;number=strtoul(value,&end,!strcmp(token,"rootmode")?8:10);
			if(errno||*end||number>UINT32_MAX)return EINVAL;
		}
		if(!strcmp(token,"fd")&&value){if(number>INT_MAX)return EINVAL;fd=number;seen|=1;}
		else if(!strcmp(token,"rootmode")&&value){super->rootmode=number;seen|=2;}
		else if(!strcmp(token,"user_id")&&value){super->uid=number;seen|=4;}
		else if(!strcmp(token,"group_id")&&value){super->gid=number;seen|=8;}
		else if(!strcmp(token,"max_read")&&value){if(!number)return EINVAL;super->max_read=MIN(number,FUSE_MAX_READ);}
		else if(!strcmp(token,"allow_other")&&!value)super->allow_other=true;
		else if(!strcmp(token,"default_permissions")&&!value)super->default_permissions=true;
		else return EINVAL;
	}
	if(seen!=15||!S_ISDIR(super->rootmode)||(super->rootmode&~(S_IFMT|07777)))return EINVAL;
	if(!(fo=fd_get(fd)))return EBADF;
	r=fuse_dev_connect(fo,&super->transport);
	file_unref(fo);
	return r;
}

static int fuse_connections_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	char text[1024];
	size_t used=0;
	(void)context;
	spinlock_lock(&connections_lock);
	for(fuse_connection*c=connections;c&&used+32<sizeof(text);c=c->next)
		used+=snprintf(text+used,sizeof(text)-used,"%llu\n",(unsigned long long)c->id);
	spinlock_unlock(&connections_lock);
	*done=offset<used?MIN(size,used-offset):0;
	if(*done)memcpy(buffer,text+offset,*done);
	return 0;
}

static int fuse_abort_write(void*context,const void*buffer,size_t size){
	char text[32],*end;
	unsigned long long id;
	(void)context;
	if(!size||size>=sizeof(text))return EINVAL;
	memcpy(text,buffer,size);text[size]=0;
	id=strtoull(text,&end,10);
	if(end==text||(*end&&strcmp(end,"\n")))return EINVAL;
	return fuse_connection_abort_by_id(id);
}

static const sysfs_attribute fuse_connections_attr={.path="/fs/fuse/connections",.mode=0444,
	.read=fuse_connections_read};
static const sysfs_attribute fuse_abort_attr={.path="/fs/fuse/abort",.mode=0200,
	.read=fuse_connections_read,.write=fuse_abort_write};

int fuse_dev_init(void){
	int r=devfs_register("fuse",FILE_CHAR,makedev(10,229),0666,&fuse_dev_ops,NULL);
	if(r)return r;
	if((r=sysfs_register_attribute(&fuse_connections_attr)))return r;
	return sysfs_register_attribute(&fuse_abort_attr);
}
