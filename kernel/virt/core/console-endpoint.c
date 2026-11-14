/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Console endpoints and their client streams.
 *
 * ConsoleOpen publishes one endpoint and hands the caller a stream file;
 * Attach hands another client its own stream on the same guest console.
 * The model side (virt_console_read/write) is what a UART or virtio
 * console uses. Nothing here is a device node or a new daemon: each
 * stream is an anonymous file whose reads drain a bounded output ring and
 * whose writes fill a bounded input ring the model drains.
 */

#define TAG "virt-console"
#include"bus-private.h"
#include<kernel/virt/console.h>
#include<kernel/core/log.h>
#include<kernel/ns/capable.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

typedef struct virt_console_link virt_console_link;

struct virt_console_link{
	virt_console_link*next;
	virt_console*console;
	file*fo;
	wait_queue wait;
	uint8_t out[VIRT_CONSOLE_OUTPUT_SIZE];
	size_t head,count;
	uint64_t epoch,rx_bytes,tx_bytes,dropped;
	bool closed;
};

struct virt_console{
	virt_console*next;
	unsigned refs;
	uint64_t id;
	char path[48];
	spinlock lock;
	wait_queue input_wait;
	wait_queue input_space;
	uint8_t in[VIRT_CONSOLE_INPUT_SIZE];
	size_t in_head,in_count;
	virt_console_link*links;
	unsigned attachments;
	uint64_t epoch,rx_bytes,tx_bytes,dropped;
	bool stopped,retired,unlinked,freed;
	ipcbus_kproperty*props[4];
	ipcbus_kmethod*attach_method;
	ipcbus_kmethod*stop_method;
	work_struct work;
};

static spinlock console_lock;
static virt_console*consoles;
static uint64_t console_next_id;
static filesystem*console_fs;

/* ------------------------------------------------------------ ring buffers */

/* Copy what fits, newest bytes win: returns how many source bytes were
 * taken and adds what had to go to *dropped. The lock is held. */
static size_t ring_append(uint8_t*ring,size_t capacity,size_t*head,
	size_t*count,const uint8_t*src,size_t len,uint64_t*dropped){
	size_t taken;
	if(len>capacity){
		src+=len-capacity;
		if(dropped)*dropped+=len-capacity;
		taken=capacity;
		len=capacity;
	}else taken=len;
	if(len+*count>capacity){
		size_t over=len+*count-capacity;
		*head=(*head+over)%capacity;
		*count-=over;
		if(dropped)*dropped+=over;
	}
	size_t tail=(*head+*count)%capacity;
	size_t first=MIN(len,capacity-tail);
	memcpy(ring+tail,src,first);
	if(len>first)memcpy(ring,src+first,len-first);
	*count+=len;
	return taken;
}

/* The oldest bytes, as much as fits. The lock is held. */
static size_t ring_take(uint8_t*ring,size_t capacity,size_t*head,
	size_t*count,uint8_t*dst,size_t len){
	size_t got=MIN(len,*count);
	size_t first=MIN(got,capacity-*head);
	memcpy(dst,ring+*head,first);
	if(got>first)memcpy(dst+first,ring,got-first);
	*head=(*head+got)%capacity;
	*count-=got;
	return got;
}

/* ------------------------------------------------------------ stream files */

static void console_destroy_objects(virt_console*c);

static int console_stream_read(
	file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos
){
	virt_console_link*l=fo?fo->userdata:NULL;
	virt_console*c=l?l->console:NULL;
	size_t got=0;
	int r=0;
	(void)pos;
	if(reads)*reads=0;
	if(unlikely(!l||!c))RET(EBADF);
	if(!to_read)return 0;
	spinlock_lock(&c->lock);
	while(!l->count){
		/* A stopped endpoint or a closed stream is end of file, which is
		 * how a client learns its guest console ended. */
		if(c->stopped||l->closed)goto done;
		if(has_bit(fo->flags,FILE_NONBLOCK)){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded(&l->wait,&c->lock))!=0)goto done;
	}
	got=ring_take(l->out,sizeof(l->out),&l->head,&l->count,buff,to_read);
	l->rx_bytes+=got;
	c->rx_bytes+=got;
done:
	spinlock_unlock(&c->lock);
	if(reads)*reads=got;
	if(got)return 0;
	return r?SETERR(r):0;
}

static int console_stream_write(
	file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos
){
	virt_console_link*l=fo?fo->userdata:NULL;
	virt_console*c=l?l->console:NULL;
	size_t put=0;
	int r=0;
	(void)pos;
	if(writes)*writes=0;
	if(unlikely(!l||!c))RET(EBADF);
	if(!to_write)return 0;
	spinlock_lock(&c->lock);
	while(put<to_write){
		if(c->stopped||l->closed){r=EPIPE;break;}
		if(c->in_count<sizeof(c->in)){
			size_t space=sizeof(c->in)-c->in_count;
			size_t chunk=MIN(to_write-put,space);
			ring_append(c->in,sizeof(c->in),&c->in_head,&c->in_count,
				(const uint8_t*)buff+put,chunk,&c->dropped);
			put+=chunk;
			l->tx_bytes+=chunk;
			break;
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)){r=EAGAIN;break;}
		if((r=wait_queue_wait_guarded(&c->input_space,&c->lock))!=0)break;
	}
	if(put)wait_queue_wake(&c->input_wait);
	spinlock_unlock(&c->lock);
	if(writes)*writes=put;
	if(put)return 0;
	return r?SETERR(r):0;
}

static int console_stream_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int console_stream_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int console_stream_get_size(file*fo,size_t*size){
	(void)fo;
	if(size)*size=0;
	RET(ESPIPE);
}

static uint32_t console_stream_poll(file*fo,poll_table*table){
	virt_console_link*l=fo?fo->userdata:NULL;
	virt_console*c=l?l->console:NULL;
	uint32_t mask=0;
	if(unlikely(!l||!c))return POLLNVAL;
	poll_wait_key(fo,&l->wait,table,POLLIN|POLLRDNORM|POLLHUP);
	spinlock_lock(&c->lock);
	if(l->count)mask|=POLLIN|POLLRDNORM;
	if(c->stopped||l->closed||c->retired)mask|=POLLHUP;
	if(c->in_count<sizeof(c->in))mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&c->lock);
	return mask;
}

static int console_stream_close(file*fo){
	virt_console_link*l=fo?fo->userdata:NULL;
	virt_console*c=l?l->console:NULL;
	bool retire=false;
	virt_console_link**link;
	if(!l||!c)return 0;
	fo->userdata=NULL;
	spinlock_lock(&c->lock);
	l->closed=true;
	link=&c->links;
	while(*link&&*link!=l)link=&(*link)->next;
	if(*link)*link=l->next;
	if(c->attachments)c->attachments--;
	if(!c->attachments&&!c->retired){c->retired=true;retire=true;}
	wait_queue_wake(&l->wait);
	wait_queue_wake(&c->input_space);
	spinlock_unlock(&c->lock);
	/* The stream itself is the caller's last reference to the link; the
	 * endpoint reference goes with the last attachment, and its teardown
	 * follows from the workqueue. */
	virt_console_put(c);
	if(retire)virt_console_put(c);
	free(l);
	return 0;
}

static fs_driver console_driver={
	.name="virtconsole",
	.fs_read=console_stream_read,
	.fs_write=console_stream_write,
	.fs_close=console_stream_close,
	.fs_set_pos=console_stream_set_pos,
	.fs_get_pos=console_stream_get_pos,
	.fs_get_size=console_stream_get_size,
	.fs_poll=console_stream_poll,
};

static void console_init(void){
	if(console_fs)return;
	if(unlikely(!(console_fs=filesystem_new()))){
		log_error("cannot create the console filesystem: %s",strerr);
		return;
	}
	console_fs->drv=&console_driver;
	strlcpy(console_fs->name,"virtconsole",sizeof(console_fs->name));
}
REGISTER_TASK_INIT(console_init);

static virt_console_link*console_link_new(virt_console*c,file**out){
	virt_console_link*l;
	file*fo;
	if(!console_fs){errno=ENODEV;return NULL;}
	if(unlikely(!(l=zalloc(sizeof(*l))))){errno=ENOMEM;return NULL;}
	if(unlikely(!(fo=file_new()))){
		free(l);
		errno=ENOMEM;
		return NULL;
	}
	strlcpy(fo->name,"virtconsole:stream",sizeof(fo->name));
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=FILE_READ|FILE_WRITE;
	fo->userdata=l;
	fo->fs=filesystem_ref(console_fs);
	l->console=c;
	l->fo=fo;
	l->wait=(wait_queue)wait_queue_initiator("virtconsole");
	__atomic_add_fetch(&c->refs,1,__ATOMIC_RELAXED);
	*out=fo;
	return l;
}

int virt_console_from_stream(file *stream, virt_console **out)
{
	if (!stream || !out || !stream->fs ||
	    stream->fs->drv != &console_driver || !stream->userdata)
		return ENOTTY;
	virt_console_link *link = stream->userdata;
	virt_console *c = link->console;
	virt_console_ref(c);
	if (virt_console_ended(c)) {
		virt_console_put(c);
		return ESHUTDOWN;
	}
	*out = c;
	return 0;
}

/*
 * --------------------------------------------------------------- lifecycle
 *
 * One reference for the endpoint itself and one per attached stream, plus
 * one for every method handler in flight. The last of them retires the
 * endpoint: its ipcbus objects go from the bus workqueue, never from a
 * handler, and the memory follows the last reference.
 */

void virt_console_ref(virt_console*console){
	if(console)__atomic_add_fetch(&console->refs,1,__ATOMIC_RELAXED);
}

static void console_destroy_objects(virt_console*c){
	unsigned i;
	if(c->attach_method){
		ipcbus_kmethod_destroy(c->attach_method);
		c->attach_method=NULL;
	}
	if(c->stop_method){
		ipcbus_kmethod_destroy(c->stop_method);
		c->stop_method=NULL;
	}
	for(i=0;i<ARRAY_SIZE(c->props);i++)
		if(c->props[i]){
			ipcbus_kproperty_destroy(c->props[i]);
			c->props[i]=NULL;
		}
}

static void console_unlink(virt_console*c){
	virt_console**link;
	spinlock_lock(&console_lock);
	link=&consoles;
	while(*link&&*link!=c)link=&(*link)->next;
	if(*link)*link=c->next;
	c->unlinked=true;
	spinlock_unlock(&console_lock);
}

static void console_free(virt_console*c){
	if(__atomic_exchange_n(&c->freed,true,__ATOMIC_ACQ_REL))return;
	free(c);
}

static void console_work(work_struct*work){
	virt_console*c=container_of(work,virt_console,work);
	console_unlink(c);
	console_destroy_objects(c);
	if(!__atomic_load_n(&c->refs,__ATOMIC_ACQUIRE))console_free(c);
}

/* Only a task context may fall back to running it here; a handler queues. */
static void console_retire(virt_console*c){
	int error = virt_bus_queue_work(&c->work);
	if (error && error != EALREADY)
		log_warning("cannot queue console %llu teardown: %d",
			    (unsigned long long)c->id, error);
}

void virt_console_put(virt_console*console){
	virt_console*c=console;
	if(!c)return;
	if(__atomic_sub_fetch(&c->refs,1,__ATOMIC_ACQ_REL))return;
	console_retire(c);
}

virt_console*virt_console_lookup(uint64_t id){
	virt_console*c;
	spinlock_lock(&console_lock);
	for(c=consoles;c;c=c->next)
		if(c->id==id){__atomic_add_fetch(&c->refs,1,__ATOMIC_RELAXED);break;}
	spinlock_unlock(&console_lock);
	return c;
}

/*
 * -------------------------------------------------------------- model side
 */

int virt_console_read(virt_console*c,void*data,size_t size,size_t*read,
	bool nonblock,uint64_t timeout_ms){
	size_t got=0;
	int r=0;
	if(read)*read=0;
	if(unlikely(!c||(!data&&size)))RET(EINVAL);
	if(!size)return 0;
	spinlock_lock(&c->lock);
	while(!c->in_count){
		if(c->stopped||c->retired)goto done;
		if(nonblock){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded_timeout(&c->input_wait,&c->lock,
			timeout_ms)))goto done;
	}
	got=ring_take(c->in,sizeof(c->in),&c->in_head,&c->in_count,data,size);
done:
	spinlock_unlock(&c->lock);
	if(got)wait_queue_wake(&c->input_space);
	if(read)*read=got;
	return got?0:r;
}

int virt_console_write(virt_console*c,const void*data,size_t size,
	size_t*written){
	size_t put=0;
	if(written)*written=0;
	if(unlikely(!c||(!data&&size)))RET(EINVAL);
	if(!size)return 0;
	spinlock_lock(&c->lock);
	if(c->stopped||c->retired){
		spinlock_unlock(&c->lock);
		return 0;
	}
	for(virt_console_link*l=c->links;l;l=l->next){
		if(l->closed)continue;
		put=ring_append(l->out,sizeof(l->out),&l->head,&l->count,data,size,
			&l->dropped);
		l->tx_bytes+=put;
		wait_queue_wake(&l->wait);
	}
	c->tx_bytes+=put;
	/* The model always hands over the whole write: a client that keeps
	 * up poorly loses the oldest bytes, and the count says how many. */
	if(put<size)c->dropped+=size-put;
	spinlock_unlock(&c->lock);
	if(written)*written=size;
	return 0;
}

bool virt_console_input_ready(virt_console*c){
	bool ready;
	if(!c)return false;
	spinlock_lock(&c->lock);
	ready=c->in_count>0;
	spinlock_unlock(&c->lock);
	return ready;
}

bool virt_console_ended(virt_console*c){
	bool ended;
	if(!c)return true;
	spinlock_lock(&c->lock);
	ended=c->stopped||c->retired;
	spinlock_unlock(&c->lock);
	return ended;
}

void virt_console_stop(virt_console*c){
	virt_console_link*l;
	if(!c)return;
	spinlock_lock(&c->lock);
	if(!c->stopped){
		c->stopped=true;
		c->epoch++;
	}
	wait_queue_wake(&c->input_wait);
	wait_queue_wake(&c->input_space);
	for(l=c->links;l;l=l->next)wait_queue_wake(&l->wait);
	spinlock_unlock(&c->lock);
}

int virt_console_status(virt_console*c,ipcbus_writer*w){
	int r;
	if(!c||!w)return EINVAL;
	spinlock_lock(&c->lock);
	r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"state");
		r=ipcbus_write_string(w,c->stopped?"stopped":"open");}
	if(!r){ipcbus_write_key(w,"epoch");
		r=ipcbus_write_int(w,(int64_t)c->epoch);}
	if(!r){ipcbus_write_key(w,"attachments");
		r=ipcbus_write_int(w,(int64_t)c->attachments);}
	if(!r){ipcbus_write_key(w,"input-ready");
		r=ipcbus_write_bool(w,c->in_count>0);}
	if(!r){ipcbus_write_key(w,"rx-bytes");
		r=ipcbus_write_int(w,(int64_t)c->rx_bytes);}
	if(!r){ipcbus_write_key(w,"tx-bytes");
		r=ipcbus_write_int(w,(int64_t)c->tx_bytes);}
	if(!r){ipcbus_write_key(w,"dropped");
		r=ipcbus_write_int(w,(int64_t)c->dropped);}
	if(!r)r=ipcbus_write_map_end(w);
	spinlock_unlock(&c->lock);
	return r;
}

/*
 * ------------------------------------------------------------- ipcbus side
 */

static int read_state(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	virt_console*c=priv;
	bool stopped;
	spinlock_lock(&c->lock);
	stopped=c->stopped||c->retired;
	spinlock_unlock(&c->lock);
	return ipcbus_write_string(w,stopped?"stopped":"open");
}

static int read_epoch(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	virt_console*c=priv;
	uint64_t epoch;
	spinlock_lock(&c->lock);
	epoch=c->epoch;
	spinlock_unlock(&c->lock);
	return ipcbus_write_int(w,(int64_t)epoch);
}

static int read_counters(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	virt_console*c=priv;
	unsigned attachments;
	uint64_t epoch,rx,tx,dropped;
	int r;
	spinlock_lock(&c->lock);
	attachments=c->attachments;
	epoch=c->epoch;
	rx=c->rx_bytes;
	tx=c->tx_bytes;
	dropped=c->dropped;
	spinlock_unlock(&c->lock);
	r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"attachments");
		r=ipcbus_write_int(w,(int64_t)attachments);}
	if(!r){ipcbus_write_key(w,"epoch");
		r=ipcbus_write_int(w,(int64_t)epoch);}
	if(!r){ipcbus_write_key(w,"rx-bytes");
		r=ipcbus_write_int(w,(int64_t)rx);}
	if(!r){ipcbus_write_key(w,"tx-bytes");
		r=ipcbus_write_int(w,(int64_t)tx);}
	if(!r){ipcbus_write_key(w,"dropped");
		r=ipcbus_write_int(w,(int64_t)dropped);}
	if(!r)r=ipcbus_write_map_end(w);
	return r;
}

static virt_console*console_alloc(void){
	virt_console*c=zalloc(sizeof(*c));
	if(!c)return NULL;
	c->refs=1;
	spinlock_init(&c->lock);
	c->input_wait=(wait_queue)wait_queue_initiator("virtconsole-in");
	c->input_space=(wait_queue)wait_queue_initiator("virtconsole-space");
	INIT_WORK(&c->work,console_work);
	spinlock_lock(&console_lock);
	c->id=++console_next_id;
	spinlock_unlock(&console_lock);
	return c;
}

int virt_console_open_method(ipcbus_kcall*call,void*priv);
int virt_console_attach_method(ipcbus_kcall*call,void*priv);
int virt_console_stop_method(ipcbus_kcall*call,void*priv);

static int console_publish(virt_console*c){
	ipcbus_writer w;
	const void*data;
	size_t len;
	unsigned i;
	int r;
	snprintf(c->path,sizeof(c->path),"%s/console/%016llx",VIRT_BUS_ROOT,
		(unsigned long long)c->id);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,(int64_t)c->id);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))
		r=ipcbus_kproperty_create_mode(c->path,"ID",IPCBUS_PROP_READONLY,
			0444,data,len,NULL,NULL,&c->props[0]);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if((r=ipcbus_kproperty_create_lazy(c->path,"State",IPCBUS_PROP_READONLY,
		0444,NULL,read_state,c,&c->props[1])))return r;
	if((r=ipcbus_kproperty_create_lazy(c->path,"Epoch",IPCBUS_PROP_READONLY,
		0444,NULL,read_epoch,c,&c->props[2])))return r;
	if((r=ipcbus_kproperty_create_lazy(c->path,"Counters",IPCBUS_PROP_READONLY,
		0444,NULL,read_counters,c,&c->props[3])))return r;
	r=ipcbus_kmethod_create_group(c->path,"Attach",0,0,0700,virt_console_attach_method,c,&c->attach_method);
	if(r)return r;
	r=ipcbus_kmethod_create_group(c->path,"Stop",0,0,0700,virt_console_stop_method,c,&c->stop_method);
	if(r)return r;
	for(i=0;i<ARRAY_SIZE(c->props);i++)
		if((r=ipcbus_kproperty_set_perm(c->props[i],0,0,0500,NULL,0)))return r;
	return 0;
}

/*
 * Stage the stream and, at the commit point, link the attachment. The
 * first attachment also joins the registry there, so nothing can reach an
 * endpoint whose answer could not be delivered.
 */
static int console_answer(ipcbus_kcall*call,virt_console*c,
	virt_console_link*l,bool first){
	ipcbus_writer w;
	const void*data;
	size_t len;
	file*files[1]={l->fo};
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"stream");ipcbus_write_fd(&w,0);
	if(first){
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,c->path);
	}else{
		ipcbus_write_key(&w,"epoch");ipcbus_write_int(&w,(int64_t)c->epoch);
	}
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))
		r=ipcbus_kcall_reply_stage(call,data,len,files,1);
	ipcbus_writer_fini(&w);
	if(r)return r;
	/* Nothing below may fail. */
	if(first){
		spinlock_lock(&console_lock);
		c->next=consoles;
		consoles=c;
		c->unlinked=false;
		spinlock_unlock(&console_lock);
	}
	spinlock_lock(&c->lock);
	l->epoch=c->epoch;
	l->next=c->links;
	c->links=l;
	c->attachments++;
	spinlock_unlock(&c->lock);
	ipcbus_kcall_reply_commit(call);
	return 0;
}

int virt_console_open_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"version"};
	ipcbus_view request=ipcbus_kcall_request(call);
	virt_console*c=NULL;
	virt_console_link*l=NULL;
	file*fo=NULL;
	int64_t version;
	int status,r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))
		return -status;
	if((status=virt_bus_request_int(request,"version",&version)))
		return -status;
	if(version!=1)return -ENOTSUP;
	if(!(c=console_alloc()))return -ENOMEM;
	if((r=console_publish(c))){
		virt_console_put(c);
		return -r;
	}
	if(!(l=console_link_new(c,&fo))){
		r=errno?:ENOMEM;
		virt_console_put(c);
		return -r;
	}
	if((r=console_answer(call,c,l,true))){
		ipcbus_kcall_reply_discard(call);
		/* The close drops the endpoint with the stream. */
		file_unref(fo);
		return -r;
	}
	file_unref(fo);
	return 0;
}

int virt_console_attach_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"version"};
	virt_console*c=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	virt_console_link*l=NULL;
	file*fo=NULL;
	int64_t version;
	bool usable;
	int status,r=0;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	virt_console_ref(c);
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys)))){
		r=-status;
		goto done;
	}
	if((status=virt_bus_request_int(request,"version",&version))){
		r=-status;
		goto done;
	}
	if(version!=1){r=-ENOTSUP;goto done;}
	spinlock_lock(&c->lock);
	usable=!c->stopped&&!c->retired&&
		c->attachments<VIRT_CONSOLE_MAX_ATTACH;
	spinlock_unlock(&c->lock);
	if(!usable){r=-ENODEV;goto done;}
	if(!(l=console_link_new(c,&fo))){
		r=-(errno?:ENOMEM);
		goto done;
	}
	if((r=console_answer(call,c,l,false))){
		ipcbus_kcall_reply_discard(call);
		file_unref(fo);
		r=-r;
		goto done;
	}
	file_unref(fo);
	done:
	virt_console_put(c);
	return r;
}

int virt_console_stop_method(ipcbus_kcall*call,void*priv){
	virt_console*c=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int status,r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	virt_console_ref(c);
	if((status=virt_bus_request_keys(request,NULL,0))){
		virt_console_put(c);
		return -status;
	}
	virt_console_stop(c);
	r=virt_bus_reply_empty(call);
	virt_console_put(c);
	return r?-r:0;
}
