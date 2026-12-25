/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS system calls
 *
 * Descriptors exist only on this side of the bus: every object a call here
 * makes is handed to the process as a descriptor, and closing it is what
 * destroys the object.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/pidfd.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/capable.h>

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static int channel_close(file*fo){
	ipcbus_channel*ch=fo->private;
	fo->private=NULL;
	ipcbus_channel_destroy(ch);
	return 0;
}

static int sub_close(file*fo){
	ipcbus_sub*sub=fo->private;
	fo->private=NULL;
	ipcbus_sub_destroy(sub);
	return 0;
}

static int method_close(file*fo){
	ipcbus_method*m=fo->private;
	fo->private=NULL;
	if(m)ipcbus_method_destroy(m);
	return 0;
}

static int property_close(file*fo){
	ipcbus_property*prop=fo->private;
	fo->private=NULL;
	if(prop)ipcbus_property_release(prop);
	return 0;
}

static int async_close(file*fo){
	ipcbus_pending*p=fo->private;
	if(!p)return 0;
	fo->private=NULL;
	ipcbus_call_abandon(p);
	ipcbus_pending_put(p);
	return 0;
}

// readable once the answer is in, whether or not the bus has delivered it
static uint32_t async_poll(file*fo,poll_table*table){
	ipcbus_pending*p=fo?fo->private:NULL;
	uint32_t mask=0;
	if(!p)return POLLNVAL;
	poll_wait_key(fo,&p->wq,table,POLLIN|POLLRDNORM);
	spinlock_lock(&p->lock);
	if(p->state==IPCBUS_PEND_DONE)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&p->lock);
	return mask;
}

const file_operations ipcbus_channel_ops={.close=channel_close};
const file_operations ipcbus_sub_ops={.close=sub_close};
const file_operations ipcbus_method_ops={.close=method_close};
const file_operations ipcbus_async_ops={.close=async_close,.poll=async_poll};
const file_operations ipcbus_property_ops={.close=property_close};

/*
 * Give an object to the process. On failure the file is dropped, and its
 * close undoes the object, so the caller has nothing left to clean up.
 */
static intn_t publish(const file_operations*ops,void*object,const char*name,uint32_t flags){
	file*fo;
	int fd;
	if(!(fo=file_new())){
		file f={.ops=ops,.private=object};
		ops->close(&f);
		return -ENOMEM;
	}
	fo->ops=ops;
	fo->private=object;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	strlcpy(fo->name,name,sizeof(fo->name));
	if((fd=fd_install(fo,0,(flags&IPCBUS_CLOEXEC)?FD_CLOEXEC:0))<0)file_unref(fo);
	return fd;
}

/*
 * A descriptor and its file had before the object they will hold is made,
 * as sys_ipcbus_property does: one that takes a name over, or sends a call
 * that is answered at once, has done so for good, and must not then fail
 * for want of a descriptor, which would report the call failed though its
 * work was done.
 */
typedef struct fd_slot{
	int fd;
	file*fo;
}fd_slot;

static int slot_get(fd_slot*s){
	if((s->fd=fd_reserve(0))<0)return -s->fd;
	if(!(s->fo=file_new())){
		fd_unreserve(s->fd);
		return ENOMEM;
	}
	return 0;
}

// let go of unused, with no object in it
static void slot_drop(fd_slot*s){
	file_unref(s->fo);
	fd_unreserve(s->fd);
}

// the object put in it and the descriptor given: it cannot fail now, but for a slot not reserved
static intn_t slot_publish(fd_slot*s,const file_operations*ops,void*object,const char*name,uint32_t flags){
	s->fo->ops=ops;
	s->fo->private=object;
	s->fo->type=FILE_NORMAL;
	s->fo->mode=S_IRUSR;
	s->fo->flags=FILE_READ;
	strlcpy(s->fo->name,name,sizeof(s->fo->name));
	int fd=fd_install_reserved(s->fd,s->fo,(flags&IPCBUS_CLOEXEC)?FD_CLOEXEC:0);
	// as publish: the file dropped, its close undoes the object
	if(fd<0)file_unref(s->fo);
	return fd;
}

// a bus descriptor and its connection, or NULL with *error set
static file*bus_get(intn_t fd,ipcbus_conn**conn,int*error){
	file*fo=fd_get((int)fd);
	*error=EBADF;
	if(!fo)return NULL;
	if(!(*conn=ipcbus_conn_from_file(fo))){
		file_unref(fo);
		return NULL;
	}
	return fo;
}

static intn_t sys_ipcbus_create(uintn_t flags,uintn_t pool_size,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	ipcbus_conn*conn;
	int r=0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(flags&~(uintn_t)(IPCBUS_CLOEXEC|IPCBUS_FAIR_CALLS))return -EINVAL;
	if(pool_size>IPCBUS_POOL_MAX)return -EINVAL;
	if(!(conn=ipcbus_conn_new((uint32_t)pool_size,false,&r)))return -r;
	conn->fair_calls=has_bit(flags,IPCBUS_FAIR_CALLS);
	return publish(&ipcbus_bus_ops,conn,"anon_inode:[ipcbus]",(uint32_t)flags);
}

typedef enum reg_kind{
	REG_CHANNEL,
	REG_SUBSCRIBE,
	REG_METHOD,
}reg_kind;

// how a method shares its name
#define METHOD_FLAGS (IPCBUS_REG_ALLOW_REPLACE|IPCBUS_REG_REPLACE|IPCBUS_REG_QUEUE|IPCBUS_REG_SECRET|IPCBUS_REG_CANCEL|IPCBUS_REG_CAP_MASK)

// the permission bits a new object asks for, with IPCBUS_REG_MODE, else the default
static int object_mode(uint32_t flags,uint32_t mode,uint32_t*out){
	if(!(flags&IPCBUS_REG_MODE))return mode?EINVAL:0;
	if(mode&~PERM_MODE_BITS)return EINVAL;
	*out=mode;
	return 0;
}

static intn_t do_register(uintn_t busfd,uintn_t uargs,reg_kind kind){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	struct ipcbus_reg_args a;
	mm_struct*mm=current_mm();
	ipcbus_conn*conn;
	file*bus;
	intn_t fd=0;
	uint8_t mode=IPCBUS_SUB_NAME,what=IPCBUS_KIND_CHANNEL;
	uint32_t perm=kind==REG_METHOD?IPCBUS_METHOD_MODE_DEFAULT:IPCBUS_MODE_DEFAULT;
	perm_cred cred;
	int r;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if((r=object_mode(a.flags,a.mode,&perm)))return -r;
	if(kind==REG_SUBSCRIBE)r=ipcbus_sub_flags(a.flags&~(uint32_t)IPCBUS_CLOEXEC,&mode,&what);
	else if(a.flags&~(uint32_t)(IPCBUS_CLOEXEC|IPCBUS_REG_MODE|(kind==REG_METHOD?METHOD_FLAGS:0)))r=EINVAL;
	if(r)return -r;
	// one to a prefix names no object
	if(mode==IPCBUS_SUB_NAME)r=ipcbus_copy_names(mm,(uintn_t)a.path,(uintn_t)a.name,path,name);
	else r=ipcbus_copy_path(mm,(uintn_t)a.path,path);
	if(r)return -r;
	if(kind==REG_SUBSCRIBE&&(mode==IPCBUS_SUB_ACTIVATOR?!ipcbus_policy_may_activate(path):
		mode==IPCBUS_SUB_MONITOR&&!ipcbus_policy_may_monitor(path)))
		return -EACCES;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	perm_cred_current(&cred);
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);return -EACCES;
	}
	if(kind!=REG_SUBSCRIBE)r=ipcbus_path_claim(conn,path);
	else if(mode==IPCBUS_SUB_MONITOR||mode==IPCBUS_SUB_ACTIVATOR)
		r=ipcbus_path_observe(conn,path,mode==IPCBUS_SUB_ACTIVATOR);
	else r=0;
	if(r){
		file_unref(bus);
		return -r;
	}
	fd_slot slot;
	if((r=slot_get(&slot))){
		file_unref(bus);
		return -r;
	}
	switch(kind){
		case REG_CHANNEL:{
			ipcbus_channel*ch;
			if(!(r=ipcbus_channel_create(bus,path,name,perm,&ch)))
				fd=slot_publish(&slot,&ipcbus_channel_ops,ch,"anon_inode:[ipcbus-channel]",a.flags);
		}break;
		case REG_SUBSCRIBE:{
			ipcbus_sub*sub;
			if(mode==IPCBUS_SUB_NAME)r=ipcbus_sub_create(conn,bus,what,path,name,a.cookie,&sub);
			else r=ipcbus_sub_create_prefix(conn,bus,mode,what,path,a.cookie,&sub);
			if(!r)fd=slot_publish(&slot,&ipcbus_sub_ops,sub,"anon_inode:[ipcbus-sub]",a.flags);
		}break;
		default:{
			ipcbus_method*m;
			// a name taken over from another is taken for good: the descriptor is had before
			if(!(r=ipcbus_method_create(conn,bus,path,name,a.cookie,a.flags&METHOD_FLAGS,perm,0,NULL,NULL,&m)))
				fd=slot_publish(&slot,&ipcbus_method_ops,m,"anon_inode:[ipcbus-method]",a.flags);
		}break;
	}
	if(r)slot_drop(&slot);
	file_unref(bus);
	return r?-r:fd;
}

static intn_t sys_ipcbus_channel(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return do_register(busfd,uargs,REG_CHANNEL);
}

static intn_t sys_ipcbus_subscribe(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return do_register(busfd,uargs,REG_SUBSCRIBE);
}

static intn_t sys_ipcbus_method(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return do_register(busfd,uargs,REG_METHOD);
}

static intn_t sys_ipcbus_send(uintn_t chfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct ipcbus_send_args a;
	file*files[IPCBUS_MAX_FDS];
	mm_struct*mm=current_mm();
	file*fo;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(a.flags||a.reserved||a.nfds>IPCBUS_MAX_FDS)return -EINVAL;
	if(a.len>IPCBUS_PAYLOAD_MAX)return -EMSGSIZE;
	if(a.len&&!a.data)return -EFAULT;
	if(!(fo=fd_get((int)(intn_t)chfd)))return -EBADF;
	if(fo->ops!=&ipcbus_channel_ops||!fo->private){
		file_unref(fo);
		return -EBADF;
	}
	if(!(r=ipcbus_files_get(mm,(uintn_t)a.fds,a.nfds,files))){
		ipcbus_channel*ch=fo->private;
		ipcbus_msg msg={
			.type=IPCBUS_MSG_EVENT,
			.data={.mm=mm,.uaddr=(uintn_t)a.data,.len=a.len},
			.files=files,
			.nfiles=(uint16_t)a.nfds,
			.to=a.to,
		};
		ipcbus_sender_current(&msg.who,ipcbus_conn_from_file(ch->bus));
		r=msg.who.invalid?EACCES:ipcbus_channel_send(ch,&msg);
		ipcbus_sender_put(&msg.who);
		ipcbus_files_put(files,a.nfds);
	}
	file_unref(fo);
	return -r;
}

static intn_t sys_ipcbus_property(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	struct ipcbus_property_args a;
	mm_struct*mm=current_mm();
	ipcbus_property*prop=NULL;
	ipcbus_pvalue*value;
	ipcbus_sender who;
	perm_cred cred;
	uint32_t perm=IPCBUS_MODE_DEFAULT;
	ipcbus_conn*conn;
	file*bus,*fo;
	intn_t fd;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(a.reserved)return -EINVAL;
	if((r=object_mode(a.flags,a.mode,&perm)))return -r;
	if(a.len&&!a.data)return -EFAULT;
	if((r=ipcbus_copy_names(mm,(uintn_t)a.path,(uintn_t)a.name,path,name)))return -r;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	perm_cred_current(&cred);
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);
		return -EACCES;
	}
	if((r=ipcbus_path_claim(conn,path))){
		file_unref(bus);
		return -r;
	}
	/*
	 * Its descriptor first: a persistent property whose descriptor then
	 * failed would be closed as its owner's going, and left behind, made
	 * though the call that made it failed.
	 */
	if((fd=fd_reserve(0))<0){
		file_unref(bus);
		return fd;
	}
	if(!(fo=file_new())){
		fd_unreserve((int)fd);
		file_unref(bus);
		return -ENOMEM;
	}
	ipcbus_sender_current(&who,conn);
	ipcbus_src src={.mm=mm,.uaddr=(uintn_t)a.data,.len=a.len};
	if(!(r=ipcbus_pvalue_new(&src,&who,&value)))
		r=ipcbus_property_create(conn,bus,path,name,a.cookie,a.flags&~(uint32_t)(IPCBUS_CLOEXEC|IPCBUS_REG_MODE),perm,value,NULL,NULL,&prop);
	ipcbus_sender_put(&who);
	if(r){
		file_unref(fo);
		fd_unreserve((int)fd);
		fd=-r;
	}else{
		fo->ops=&ipcbus_property_ops;
		fo->private=prop;
		fo->type=FILE_NORMAL;
		fo->mode=S_IRUSR;
		fo->flags=FILE_READ;
		strlcpy(fo->name,"anon_inode:[ipcbus-property]",sizeof(fo->name));
		fd=fd_install_reserved((int)fd,fo,(a.flags&IPCBUS_CLOEXEC)?FD_CLOEXEC:0);
	}
	file_unref(bus);
	return fd;
}

// what ipcbus_prop_args says back, from version on
static int prop_args_out(mm_struct*mm,uintn_t uargs,const struct ipcbus_prop_args*a){
	size_t at=offsetof(struct ipcbus_prop_args,version);
	return mm_copy_to_user(mm,uargs+at,(const uint8_t*)a+at,sizeof(*a)-at);
}

static intn_t sys_ipcbus_property_get(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	struct ipcbus_prop_args a;
	mm_struct*mm=current_mm();
	ipcbus_desc*spill=NULL;
	ipcbus_property*prop;
	ipcbus_pvalue*value;
	ipcbus_conn*conn;
	perm_cred cred;
	ipcbus_kread read;
	size_t count;
	file*bus;
	int r,w;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	// given back whatever becomes of the read
	if(a.release)(void)ipcbus_conn_recv(conn,&a.release,1,NULL,0,0,0,&count,NULL);
	if((a.flags&&(r=EINVAL))||(a.len&&!a.data&&(r=EFAULT))||
		(r=ipcbus_copy_names(mm,(uintn_t)a.path,(uintn_t)a.name,path,name))){
		file_unref(bus);
		return -r;
	}
	memzero((uint8_t*)&a+offsetof(struct ipcbus_prop_args,version),sizeof(a)-offsetof(struct ipcbus_prop_args,version));
	a.off=IPCBUS_OFF_NONE;
	perm_cred_current(&cred);
	cred.bus=conn->id;
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);return -EACCES;
	}
	ipcbus_read_bound(&read,conn,&cred);
	if(!(r=ipcbus_property_lookup_read(path,name,&cred,PERM_READ,&read,&prop,&value))){
		a.version=value->version;
		a.value_len=value->len;
		a.pid=value->who.pid;
		a.tgid=value->who.tgid;
		a.sid=value->who.sid;
		if(value->len<=a.len){
			if(value->len)r=mm_copy_to_user(mm,(uintn_t)a.data,value->data,value->len);
		}else if(prop->scoped)r=EMSGSIZE;
		else{
			// too long for the buffer, so into the pool, as an answer would
			if(!(r=ipcbus_pvalue_spill(conn,value,&spill))){
				a.off=spill->off;
				a.handle=ipcbus_pool_handle(&conn->pool,spill);
			}
		}
		ipcbus_pvalue_put(value);
		ipcbus_property_put(prop);
	}
	// even a value that could not be taken says how long it was
	w=prop_args_out(mm,uargs,&a);
	if(spill){
		if(w)ipcbus_conn_drop(conn,spill);
		else (void)ipcbus_conn_give(conn,spill);
	}
	if(w&&!r)r=w;
	file_unref(bus);
	return -r;
}

static intn_t sys_ipcbus_property_set(uintn_t fd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	struct ipcbus_prop_args a;
	mm_struct*mm=current_mm();
	ipcbus_property*prop=NULL;
	ipcbus_conn*conn=NULL;
	ipcbus_pvalue*value;
	ipcbus_sender who;
	perm_cred cred;
	bool owner;
	file*fo;
	int r,w;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(a.flags)return -EINVAL;
	perm_cred_current(&cred);
	if(a.len&&!a.data)return -EFAULT;
	if(!(fo=fd_get((int)(intn_t)fd)))return -EBADF;
	if(fo->ops==&ipcbus_property_ops&&fo->private){
		// the property itself: whoever holds it is its owner
		prop=ipcbus_property_get(fo->private);
		owner=true;
	}else if((conn=ipcbus_conn_from_file(fo))){
		if(!(r=ipcbus_copy_names(mm,(uintn_t)a.path,(uintn_t)a.name,path,name)))
			r=ipcbus_property_lookup(path,name,NULL,0,&prop,NULL);
		// the owner's own bus writes as the owner
		owner=prop&&ipcbus_property_owned_by(prop,conn);
	}else r=EBADF;
	if(r){
		file_unref(fo);
		return -r;
	}
	if(conn){
		cred.bus=conn->id;
		if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
			ipcbus_property_put(prop);file_unref(fo);return -EACCES;
		}
	}else if(prop->conn&&!ipcbus_conn_cred_bound(prop->conn,&cred,&cred)){
		ipcbus_property_put(prop);file_unref(fo);return -EACCES;
	}
	memzero((uint8_t*)&a+offsetof(struct ipcbus_prop_args,version),sizeof(a)-offsetof(struct ipcbus_prop_args,version));
	a.off=IPCBUS_OFF_NONE;
	/* The descriptor remains the owner's handle, but its live credential
	 * must still cover the connection that created the property. */
	ipcbus_sender_current(&who,conn?conn:prop->conn);
	if((conn||prop->conn)&&who.invalid){
		ipcbus_property_put(prop);file_unref(fo);return -EACCES;
	}
	ipcbus_src src={.mm=mm,.uaddr=(uintn_t)a.data,.len=a.len};
	if(!(r=ipcbus_pvalue_new(&src,&who,&value)))
		r=ipcbus_property_write(prop,value,owner,&cred,conn,a.timeout_ms,&a.status,&a.version);
	ipcbus_sender_put(&who);
	if((w=prop_args_out(mm,uargs,&a))&&!r)r=w;
	ipcbus_property_put(prop);
	file_unref(fo);
	return -r;
}

static intn_t sys_ipcbus_property_set_many(uintn_t uargs,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct ipcbus_prop_item items[IPCBUS_PROP_MANY_MAX];
	ipcbus_property*props[IPCBUS_PROP_MANY_MAX]={0};
	ipcbus_pvalue*values[IPCBUS_PROP_MANY_MAX]={0};
	// held to the end: a handle closed meanwhile would let its property go
	file*handles[IPCBUS_PROP_MANY_MAX]={0};
	struct ipcbus_prop_many_args a;
	mm_struct*mm=current_mm();
	size_t n=0;
	perm_cred current,bounded;
	bool values_handed=false;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(a.flags||!a.count||a.count>IPCBUS_PROP_MANY_MAX)return -EINVAL;
	if((r=mm_copy_from_user(mm,items,(uintn_t)a.items,a.count*sizeof(items[0]))))return -r;
	// every value read and checked before any is written
	for(;n<a.count&&!r;n++){
		file*fo=handles[n]=fd_get(items[n].prop);
		ipcbus_sender who;
		if(!fo||fo->ops!=&ipcbus_property_ops||!fo->private)r=EBADF;
		else props[n]=ipcbus_property_get(fo->private);
		if(!r&&items[n].len&&!items[n].data)r=EFAULT;
		if(r)break;
		ipcbus_sender_current(&who,props[n]->conn);
		if(props[n]->conn&&who.invalid){r=EACCES;break;}
		ipcbus_src src={.mm=mm,.uaddr=(uintn_t)items[n].data,.len=items[n].len};
		r=ipcbus_pvalue_new(&src,&who,&values[n]);
		ipcbus_sender_put(&who);
	}
	if(!r){
		perm_cred_current(&current);
		for(size_t i=0;i<n;i++)if(props[i]->conn){
			bounded=current;
			if(!ipcbus_conn_cred_bound(props[i]->conn,&current,&bounded)||
				bounded.invalid||
				(props[i]->required_cap<=NS_CAP_LAST&&
				!(bounded.caps&(UINT64_C(1)<<props[i]->required_cap)))){
				r=EACCES;break;
			}
		}
		if(!r){
			values_handed=true;
			r=ipcbus_property_write_many(props,values,n,true,&current);
		}
	}
	if(!values_handed)for(size_t i=0;i<a.count;i++)
		if(values[i])ipcbus_pvalue_put(values[i]);
	for(size_t i=0;i<a.count;i++){
		ipcbus_property_put(props[i]);
		if(handles[i])file_unref(handles[i]);
	}
	return -r;
}

/*
 * The method a call goes to, started by its activator when nobody serves
 * it and the caller lets it be, if the caller may call it.
 */
static int find_method(const char*path,const char*name,const perm_cred*cred,uint32_t flags,int timeout_ms,ipcbus_method**m){
	int r=ipcbus_call_lookup(path,name,cred,m);
	if(r!=ENOENT||(flags&IPCBUS_CALL_NO_ACTIVATE))return r;
	if((r=ipcbus_activate(path,name,timeout_ms,m)))return r;
	if(!(ipcbus_perm_allows((*m)->entry,&(*m)->perm,cred,PERM_EXEC)&&
		((*m)->required_cap>NS_CAP_LAST||(cred&&
			(cred->caps&(UINT64_C(1)<<(*m)->required_cap)))))){
		ipcbus_method_put(*m);
		*m=NULL;
		r=EACCES;
	}
	if(!r&&(r=security_ipcbus_method_call(cred,(*m)->entry))){ipcbus_method_put(*m);*m=NULL;}
	return r;
}

// a client that only calls gives its answers' space back through its calls
static void call_release(ipcbus_conn*conn,const struct ipcbus_call_args*a){
	size_t count;
	if(a->release)(void)ipcbus_conn_recv(conn,&a->release,1,NULL,0,0,0,&count,NULL);
}

/*
 * The arguments shared by both kinds of call, checked once what they give
 * back has gone back: a release is never lost to a call that fails.
 */
static int call_check(mm_struct*mm,const struct ipcbus_call_args*a,uint32_t flags,char*path,char*name){
	if(a->flags&~flags||a->nfds>IPCBUS_MAX_FDS)return EINVAL;
	if(a->len>IPCBUS_PAYLOAD_MAX)return EMSGSIZE;
	if(a->len&&!a->data)return EFAULT;
	return ipcbus_copy_names(mm,(uintn_t)a->path,(uintn_t)a->name,path,name);
}

#define KERNEL_REQUEST_STACK 512U

/*
 * A kernel method reads its request from kernel memory, checked: a small
 * one copied to stack, given by the caller, a larger one to the heap. The
 * descriptors it names land in kc->files, held until the handler returns.
 */
static int kernel_request(mm_struct*mm,const struct ipcbus_call_args*a,ipcbus_kcall*kc,file**files,uint64_t*stack){
	ipcbus_value_check_info info={.nfds=a->nfds};
	uint8_t*buf=(uint8_t*)stack;
	int r;
	if(a->len>KERNEL_REQUEST_STACK&&!(buf=malloc(a->len)))return ENOMEM;
	// an empty request, a NULL value, has nothing to read
	if((a->len&&(r=mm_copy_from_user(mm,buf,(uintn_t)a->data,a->len)))||(r=ipcbus_value_check(buf,a->len,&info))||
		(r=ipcbus_files_get(mm,(uintn_t)a->fds,a->nfds,files))){
		if(kc->secret&&a->len)explicit_bzero(buf,a->len);
		if(buf!=(uint8_t*)stack)free(buf);
		return r;
	}
	kc->req=buf;
	kc->files=files;
	kc->nfiles=(uint16_t)a->nfds;
	return 0;
}

static void kernel_request_done(uint64_t*stack,ipcbus_kcall*kc){
	if(kc->secret&&kc->req_len)explicit_bzero((void*)kc->req,kc->req_len);
	if(kc->req!=(uint8_t*)stack)free((void*)kc->req);
	ipcbus_files_put(kc->files,kc->nfiles);
}

/*
 * A synchronous answer's descriptors into the caller, as many as it has
 * room for, the rest dropped; only once their numbers reached the caller,
 * which until then are set aside with nothing behind them: one closed by
 * number would be whatever another thread opened there meanwhile.
 */
static int reply_files(mm_struct*mm,struct ipcbus_call_args*a,file**files,uint16_t*nfiles){
	int32_t fds[IPCBUS_MAX_FDS];
	for(size_t i=0;i<*nfiles;i++){
		int error=security_file_receive(files[i]);
		if(error){ipcbus_files_put(files,*nfiles);*nfiles=0;return error;}
	}
	size_t n=ipcbus_files_reserve(MIN((size_t)*nfiles,(size_t)a->reply_fds_cap),fds);
	int r=0;
	if(n&&(r=mm_copy_to_user(mm,(uintn_t)a->reply_fds,fds,n*sizeof(fds[0])))){
		ipcbus_files_unreserve(fds,n);
		n=0;
	}
	ipcbus_files_place(files,*nfiles,fds,n,a->flags);
	*nfiles=0;
	a->reply_nfds=(uint32_t)n;
	return r;
}

// a kernel method answers right here, in the caller's context
static int call_kernel(
	ipcbus_conn*conn,ipcbus_method*m,mm_struct*mm,const perm_cred*cred,
	const ipcbus_kread*read,struct ipcbus_call_args*a,ipcbus_desc**spill_out
){
	uint64_t stack[KERNEL_REQUEST_STACK/8];
	ipcbus_kcall kc={
		.req_len=a->len,
		.mm=mm,
		.ureply=(uintn_t)a->reply,
		.ufds=(uintn_t)a->reply_fds,
		.cap=MIN(a->reply_cap,IPCBUS_INLINE_REPLY),
		.fds_cap=a->reply_fds_cap,
		.fd_flags=a->flags&IPCBUS_CLOEXEC,
		.caller=conn,
		.cred=cred,
		.read=read,
		.secret=(m->flags&IPCBUS_REG_SECRET)!=0,
	};
	file*files[IPCBUS_MAX_FDS];
	int32_t status=0;
	int r;
	*spill_out=NULL;
	if((r=kernel_request(mm,a,&kc,files,stack)))return r;
	ipcbus_sender_current(&kc.who,conn);
	if(kc.who.invalid){
		kernel_request_done(stack,&kc);return EACCES;
	}
	r=ipcbus_kmethod_invoke(m,&kc,&status);
	kernel_request_done(stack,&kc);
	ipcbus_sender_put(&kc.who);
	a->reply_len=(uint32_t)kc.reply_len;
	a->status=status;
	a->reply_flags=kc.reply_flags;
	if(kc.spill){
		// known only once the handler returned, after it answered
		((struct ipcbus_msg_hdr*)(conn->pool.base+kc.spill->off))->status=status;
		a->reply_off=kc.spill->off;
		a->reply_handle=ipcbus_pool_handle(&conn->pool,kc.spill);
		*spill_out=kc.spill;
		kc.spill=NULL;
	}else if(kc.stage==IPCBUS_REPLY_COMMITTED){
		a->reply_nfds=kc.installed_nfds;
	}else if(!r&&kc.reply_error)r=kc.reply_error;
	else if(!r&&kc.reply_len>kc.cap)r=EMSGSIZE;
	/* Only a stage that never reached its commit point still owns the
	 * numbers, files and bytes; the commit handed them to the table. */
	if(kc.stage==IPCBUS_REPLY_STAGED){
		ipcbus_kcall_reply_discard(&kc);
	}else if(kc.stage==IPCBUS_REPLY_COMMITTED){
		WARN_ON(kc.reply_nfiles||kc.staged_nfiles||kc.staged||kc.nslots);
	}else if(!r){
		r=reply_files(mm,a,kc.reply_files,&kc.reply_nfiles);
	}else{
		ipcbus_files_put(kc.reply_files,kc.reply_nfiles);
		kc.reply_nfiles=0;
	}
	return r;
}

/*
 * An asynchronous call to a kernel method is answered before this returns:
 * the REPLY is queued already and the descriptor is ready at once.
 */
static intn_t call_kernel_async(ipcbus_conn*conn,file*bus,ipcbus_method*m,mm_struct*mm,const perm_cred*cred,const ipcbus_kread*read,const struct ipcbus_call_args*a,fd_slot*slot){
	uint64_t stack[KERNEL_REQUEST_STACK/8];
	ipcbus_kcall kc={
		.req_len=a->len,
		.mm=mm,
		.caller=conn,
		.to_pool=true,
		.cookie=a->cookie,
		.cred=cred,
		.read=read,
		.secret=(m->flags&IPCBUS_REG_SECRET)!=0,
	};
	file*files[IPCBUS_MAX_FDS];
	ipcbus_pending*p;
	int32_t status=0;
	int r;
	if((r=kernel_request(mm,a,&kc,files,stack))){
		slot_drop(slot);
		return -r;
	}
	ipcbus_sender_current(&kc.who,conn);
	if(kc.who.invalid){
		kernel_request_done(stack,&kc);slot_drop(slot);return -EACCES;
	}
	if(!(p=ipcbus_pending_new(conn,m,true))){
		kernel_request_done(stack,&kc);
		ipcbus_sender_put(&kc.who);
		slot_drop(slot);
		return -ENOMEM;
	}
	p->bus=file_ref(bus);
	p->cookie=a->cookie;
	// nobody else can see it, so it is the handler's to answer
	p->state=IPCBUS_PEND_CLAIMED;
	r=ipcbus_kmethod_invoke(m,&kc,&status);
	kernel_request_done(stack,&kc);
	ipcbus_sender_put(&kc.who);
	// a handler that gave no answer still answered with its status
	if(!r&&!kc.spill)r=kc.reply_error?:kc.reply_len?EMSGSIZE:ipcbus_kcall_reply(&kc,NULL,0);
	if(kc.spill){
		((struct ipcbus_msg_hdr*)(conn->pool.base+kc.spill->off))->status=status;
		spinlock_lock(&conn->lock);
		kc.spill->pending=ipcbus_pending_get(p);
		p->reply_desc=kc.spill;
		spinlock_unlock(&conn->lock);
	}
	ipcbus_call_finish(p,r,status);
	// the handler ran, whatever it did is done: its descriptor was had before
	return slot_publish(slot,&ipcbus_async_ops,p,"anon_inode:[ipcbus-async]",a->flags);
}

// a call nobody waits for: a kernel method's answer goes nowhere, a bus method gets no pending call
static int call_oneway(ipcbus_conn*conn,ipcbus_method*m,mm_struct*mm,const perm_cred*cred,const ipcbus_kread*read,const struct ipcbus_call_args*a){
	file*files[IPCBUS_MAX_FDS];
	int r;
	if(m->fn){
		uint64_t stack[KERNEL_REQUEST_STACK/8];
		ipcbus_kcall kc={
			.req_len=a->len,.mm=mm,.caller=conn,.noreply=true,.cred=cred,
			.read=read,
			.secret=(m->flags&IPCBUS_REG_SECRET)!=0,
		};
		int32_t status;
		if((r=kernel_request(mm,a,&kc,files,stack)))return r;
		ipcbus_sender_current(&kc.who,conn);
		if(kc.who.invalid){kernel_request_done(stack,&kc);return EACCES;}
		r=ipcbus_kmethod_invoke(m,&kc,&status);
		kernel_request_done(stack,&kc);
		ipcbus_sender_put(&kc.who);
		return r;
	}
	if((r=ipcbus_files_get(mm,(uintn_t)a->fds,a->nfds,files)))return r;
	ipcbus_msg msg={
		.data={.mm=mm,.uaddr=(uintn_t)a->data,.len=a->len},
		.files=files,
		.nfiles=(uint16_t)a->nfds,
	};
	ipcbus_sender_current(&msg.who,conn);
	if(conn&&!conn->kernel&&msg.who.invalid){
		ipcbus_sender_put(&msg.who);
		ipcbus_files_put(files,a->nfds);
		return EACCES;
	}
	r=ipcbus_call_oneway(m,&msg,cred);
	ipcbus_sender_put(&msg.who);
	ipcbus_files_put(files,a->nfds);
	return r;
}

static int call_user(ipcbus_conn*conn,ipcbus_method*m,mm_struct*mm,struct ipcbus_call_args*a,ipcbus_desc**spill_out){
	file*files[IPCBUS_MAX_FDS];
	ipcbus_pending*p;
	int r;
	*spill_out=NULL;
	if(!(p=ipcbus_pending_new(conn,m,false)))return ENOMEM;
	// staged and copied out up to this much, past it into our pool
	p->reply_cap=MIN(a->reply_cap,IPCBUS_INLINE_REPLY);
	if((r=ipcbus_files_get(mm,(uintn_t)a->fds,a->nfds,files))){
		ipcbus_pending_put(p);
		return r;
	}
	ipcbus_msg msg={
		.data={.mm=mm,.uaddr=(uintn_t)a->data,.len=a->len},
		.files=files,
		.nfiles=(uint16_t)a->nfds,
	};
	ipcbus_sender_current(&msg.who,conn);
	if(conn&&!conn->kernel&&msg.who.invalid){
		ipcbus_files_put(files,a->nfds);ipcbus_pending_put(p);return EACCES;
	}
	r=ipcbus_call_start(p,&msg);
	ipcbus_sender_put(&msg.who);
	ipcbus_files_put(files,a->nfds);
	if(!r)r=ipcbus_call_wait(p,a->timeout_ms);
	if(!r||r==EMSGSIZE){
		a->reply_len=p->reply_len;
		a->status=p->status;
		a->reply_flags=p->reply_flags;
	}
	if(!r){
		if(p->reply_len&&p->reply_len<=p->reply_cap)
			r=mm_copy_to_user(mm,(uintn_t)a->reply,p->inline_buf,p->reply_len);
		if(p->spill){
			a->reply_off=p->spill->off;
			a->reply_handle=ipcbus_pool_handle(&conn->pool,p->spill);
			*spill_out=p->spill;
			p->spill=NULL;
		}
		// descriptors only with an answer that arrived, else the call drops them
		if(!r)r=reply_files(mm,a,p->files,&p->nfiles);
	}
	ipcbus_pending_put(p);
	return r;
}

static intn_t sys_ipcbus_call(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	struct ipcbus_call_args a;
	mm_struct*mm=current_mm();
	uint64_t started=timer_read_milliseconds();
	ipcbus_desc*spill=NULL;
	ipcbus_method*m;
	ipcbus_conn*conn;
	perm_cred cred;
	ipcbus_kread read;
	file*bus;
	int r,w;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	call_release(conn,&a);
	perm_cred_current(&cred);
	cred.bus=conn->id;
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);return -EACCES;
	}
	ipcbus_read_bound(&read,conn,&cred);
	if((r=call_check(mm,&a,IPCBUS_CLOEXEC|IPCBUS_CALL_NOREPLY|IPCBUS_CALL_NO_ACTIVATE,path,name))||(a.reply_cap&&!a.reply&&(r=EFAULT))||
		(a.reply_fds_cap>IPCBUS_MAX_FDS&&(r=EINVAL))){
		file_unref(bus);
		return -r;
	}
	a.reply_len=0;
	a.status=0;
	a.reply_off=IPCBUS_OFF_NONE;
	a.reply_handle=0;
	a.reply_nfds=0;
	a.reply_flags=0;
	if(!(r=find_method(path,name,&cred,a.flags,a.timeout_ms,&m))){
		// the call's time is the whole of it: what waiting for the method to be started took is gone from it
		if(a.timeout_ms>0){
			uint64_t spent=timer_read_milliseconds()-started;
			a.timeout_ms=spent>=(uint64_t)a.timeout_ms?1:a.timeout_ms-(int32_t)spent;
		}
		if(a.flags&IPCBUS_CALL_NOREPLY)r=call_oneway(conn,m,mm,&cred,&read,&a);
		else r=m->fn?call_kernel(conn,m,mm,&cred,&read,&a,&spill):call_user(conn,m,mm,&a,&spill);
		ipcbus_method_put(m);
	}
	// even a failed call says how long the answer it could not take was
	w=mm_copy_to_user(mm,uargs+offsetof(struct ipcbus_call_args,reply_len),&a.reply_len,sizeof(a)-offsetof(struct ipcbus_call_args,reply_len));
	if(spill){
		if(!r&&!w)(void)ipcbus_conn_give(conn,spill);
		else ipcbus_conn_drop(conn,spill);
	}
	if(w&&!r)r=w;
	file_unref(bus);
	return -r;
}

static intn_t sys_ipcbus_call_async(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	file*files[IPCBUS_MAX_FDS];
	struct ipcbus_call_args a;
	mm_struct*mm=current_mm();
	ipcbus_pending*p=NULL;
	ipcbus_method*m;
	ipcbus_conn*conn;
	perm_cred cred;
	ipcbus_kread read;
	file*bus;
	intn_t fd;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	call_release(conn,&a);
	perm_cred_current(&cred);
	cred.bus=conn->id;
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);return -EACCES;
	}
	ipcbus_read_bound(&read,conn,&cred);
	if((r=call_check(mm,&a,IPCBUS_CLOEXEC|IPCBUS_CALL_NO_ACTIVATE,path,name))||
		(r=find_method(path,name,&cred,a.flags,a.timeout_ms,&m))){
		file_unref(bus);
		return -r;
	}
	// had before the call goes out, which cannot be taken back once it has
	fd_slot slot;
	if((r=slot_get(&slot))){
		ipcbus_method_put(m);
		file_unref(bus);
		return -r;
	}
	if(m->fn){
		fd=call_kernel_async(conn,bus,m,mm,&cred,&read,&a,&slot);
		ipcbus_method_put(m);
		file_unref(bus);
		return fd;
	}
	if(!(p=ipcbus_pending_new(conn,m,true)))r=ENOMEM;
	ipcbus_method_put(m);
	if(r){
		slot_drop(&slot);
		file_unref(bus);
		return -r;
	}
	p->bus=file_ref(bus);
	p->cookie=a.cookie;
	if((r=ipcbus_files_get(mm,(uintn_t)a.fds,a.nfds,files))){
		ipcbus_pending_put(p);
		slot_drop(&slot);
		file_unref(bus);
		return -r;
	}
	ipcbus_msg msg={
		.data={.mm=mm,.uaddr=(uintn_t)a.data,.len=a.len},
		.files=files,
		.nfiles=(uint16_t)a.nfds,
	};
	ipcbus_sender_current(&msg.who,conn);
	if(msg.who.invalid){
		ipcbus_files_put(files,a.nfds);
		ipcbus_pending_put(p);slot_drop(&slot);file_unref(bus);
		return -EACCES;
	}
	r=ipcbus_call_start(p,&msg);
	ipcbus_sender_put(&msg.who);
	ipcbus_files_put(files,a.nfds);
	file_unref(bus);
	if(r){
		ipcbus_pending_put(p);
		slot_drop(&slot);
		return -r;
	}
	fd=slot_publish(&slot,&ipcbus_async_ops,p,"anon_inode:[ipcbus-async]",a.flags);
	return fd;
}

// answer a call from the server's own memory, args already copied in
static int do_reply(ipcbus_conn*conn,mm_struct*mm,const struct ipcbus_reply_args*a){
	file*files[IPCBUS_MAX_FDS];
	int r;
	if(a->flags&~IPCBUS_REPLY_ERROR||a->nfds>IPCBUS_MAX_FDS)return EINVAL;
	if(a->len>IPCBUS_PAYLOAD_MAX)return EMSGSIZE;
	if(a->len&&!a->data)return EFAULT;
	if((r=ipcbus_files_get(mm,(uintn_t)a->fds,a->nfds,files)))return r;
	ipcbus_msg msg={
		.flags=(a->flags&IPCBUS_REPLY_ERROR)?IPCBUS_MSGF_ERROR:0,
		.data={.mm=mm,.uaddr=(uintn_t)a->data,.len=a->len},
		.files=files,
		.nfiles=(uint16_t)a->nfds,
	};
	ipcbus_sender_current(&msg.who,conn);
	if(conn&&!conn->kernel&&msg.who.invalid){
		ipcbus_files_put(files,a->nfds);return EACCES;
	}
	r=ipcbus_reply(conn,a->call_id,a->status,&msg);
	ipcbus_sender_put(&msg.who);
	ipcbus_files_put(files,a->nfds);
	return r;
}

static intn_t sys_ipcbus_reply(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct ipcbus_reply_args a;
	mm_struct*mm=current_mm();
	ipcbus_conn*conn;
	perm_cred cred;
	file*bus;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	perm_cred_current(&cred);
	if(!ipcbus_conn_cred_bound(conn,&cred,&cred)){
		file_unref(bus);return -EACCES;
	}
	r=do_reply(conn,mm,&a);
	file_unref(bus);
	return -r;
}

#define RELEASE_CHUNK 64U

// give back the handles a receive lists out of line, bad when one of them could not be
static int recv_release(ipcbus_conn*conn,mm_struct*mm,const struct ipcbus_recv_args*a,bool*bad){
	uint32_t release[RELEASE_CHUNK];
	size_t done=0,count;
	int r;
	while(done<a->nrelease){
		size_t n=MIN((size_t)a->nrelease-done,(size_t)RELEASE_CHUNK);
		if((r=mm_copy_from_user(mm,release,
			(uintn_t)a->release+done*sizeof(release[0]),n*sizeof(release[0]))))return r;
		if(ipcbus_conn_recv(conn,release,n,NULL,0,0,0,&count,NULL)==EINVAL)*bad=true;
		done+=n;
	}
	return 0;
}

static intn_t sys_ipcbus_recv(uintn_t busfd,uintn_t uargs,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct ipcbus_recv_ent ents[IPCBUS_RECV_BATCH];
	struct ipcbus_recv_args a;
	mm_struct*mm=current_mm();
	ipcbus_conn*conn;
	size_t count=0,cap;
	bool bad=false,fault=false;
	file*bus;
	perm_cred caller,bounded;
	int r,reply_r=0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if((r=mm_copy_from_user(mm,&a,uargs,sizeof(a))))return -r;
	if(a.flags&~((uint32_t)IPCBUS_CLOEXEC|IPCBUS_RECV_REPLY))return -EINVAL;
	if(a.nrelease_inline>IPCBUS_RELEASE_INLINE)return -EINVAL;
	if(a.nrelease>IPCBUS_RELEASE_MAX||
		a.nrelease>SIZE_MAX/sizeof(uint32_t))return -EINVAL;
	if(a.nrelease){
		uintn_t release_addr=(uintn_t)a.release;
		size_t release_bytes=(size_t)a.nrelease*sizeof(uint32_t);
		if(a.release>UINTN_MAX||release_addr<VIRT_USER_START||
			release_addr>VIRT_USER_END||
			release_bytes>VIRT_USER_END-release_addr)return -EFAULT;
	}
	if(a.ents_cap&&!a.ents)return -EFAULT;
	if(!(bus=bus_get((intn_t)busfd,&conn,&r)))return -r;
	perm_cred_current(&caller);
	if(!ipcbus_conn_cred_live(conn,&caller)||
		!ipcbus_conn_cred_bound(conn,&caller,&bounded)){
		// the space is given back all the same, as a call or a property read does
		if(!(r=recv_release(conn,mm,&a,&bad))&&a.nrelease_inline)
			(void)ipcbus_conn_recv(conn,a.release_inline,a.nrelease_inline,NULL,0,0,0,&count,NULL);
		file_unref(bus);
		return r?-r:-EACCES;
	}
	// a non-blocking descriptor never waits
	if(has_bit(bus->flags,FILE_NONBLOCK))a.timeout_ms=0;
	/*
	 * The caller gave up on an answer it no longer waits for, nothing to
	 * report. An answer that fails is reported, after the space is given
	 * back all the same, and with nothing received.
	 */
	if(has_bit(a.flags,IPCBUS_RECV_REPLY)&&(reply_r=do_reply(conn,mm,&a.reply))==ENOENT)reply_r=0;
	if(reply_r){
		a.ents_cap=0;
		a.timeout_ms=0;
	}
	if((r=recv_release(conn,mm,&a,&bad))){
		file_unref(bus);
		return -r;
	}
	cap=MIN((size_t)a.ents_cap,(size_t)IPCBUS_RECV_BATCH);
	/*
	 * Where what is received goes, known writable before anything is taken
	 * off the queue for it. The final copy may still fault, so descriptor
	 * installation remains deferred until that copy completes.
	 */
	if(cap&&!bad){
		memzero(ents,cap*sizeof(ents[0]));
		if(mm_copy_to_user(mm,(uintn_t)a.ents,ents,cap*sizeof(ents[0])))fault=true;
	}
	/*
	 * The inline handles go back under the same lock the receive takes; one
	 * of the others that could not means nothing is received.
	 */
	ipcbus_recv_batch batch={0};
	r=ipcbus_conn_recv_as(conn,a.release_inline,a.nrelease_inline,ents,bad||fault?0:cap,a.timeout_ms,a.flags&IPCBUS_CLOEXEC,&bounded,&count,&batch);
	if(reply_r){
		ipcbus_conn_recv_finish(&batch,false);
		file_unref(bus);
		return -reply_r;
	}
	if(fault){
		ipcbus_conn_recv_finish(&batch,false);
		file_unref(bus);
		return -EFAULT;
	}
	if(bad||!cap){
		ipcbus_conn_recv_finish(&batch,false);
		file_unref(bus);
		return bad||r==EINVAL?-EINVAL:0;
	}
	if(!r&&count){
		r=mm_copy_to_user(mm,(uintn_t)a.ents,ents,count*sizeof(ents[0]));
	}
	ipcbus_conn_recv_finish(&batch,!r);
	file_unref(bus);
	return r?-r:(intn_t)count;
}

// the entry, description, permissions and charge of the channel, method or property fo is
static int object_of(file*fo,ipcbus_entry**e,ipcbus_pvalue***slot,ipcbus_perm**perm,ipcbus_charge**charge){
	if(!fo->private)return EBADF;
	if(fo->ops==&ipcbus_channel_ops){
		ipcbus_channel*ch=fo->private;
		*e=ch->entry;
		*slot=&ch->desc;
		*perm=&ch->perm;
		*charge=&ch->charged;
	}else if(fo->ops==&ipcbus_method_ops){
		ipcbus_method*m=fo->private;
		*e=m->entry;
		*slot=&m->desc;
		*perm=&m->perm;
		*charge=&m->charged;
	}else if(fo->ops==&ipcbus_property_ops){
		ipcbus_property*prop=fo->private;
		*e=prop->entry;
		*slot=&prop->desc;
		*perm=&prop->perm;
		*charge=&prop->charged;
	}else return EBADF;
	return 0;
}

// the description of the channel, method or property fd is
static int describe(mm_struct*mm,int fd,uintn_t uarg){
	struct ipcbus_describe_args d;
	ipcbus_pvalue*value=NULL,**slot=NULL;
	ipcbus_entry*e=NULL;
	ipcbus_perm*perm;
	ipcbus_charge*charge;
	ipcbus_sender who;
	file*fo;
	int r;
	if((r=mm_copy_from_user(mm,&d,uarg,sizeof(d))))return r;
	if(d.reserved)return EINVAL;
	if(d.len&&!d.data)return EFAULT;
	if(!(fo=fd_get(fd)))return EBADF;
	r=object_of(fo,&e,&slot,&perm,&charge);
	if(!r&&d.len){
		ipcbus_src src={.mm=mm,.uaddr=(uintn_t)d.data,.len=d.len};
		ipcbus_sender_current(&who,NULL);
		r=ipcbus_pvalue_new(&src,&who,&value);
		ipcbus_sender_put(&who);
	}
	if(!r)r=ipcbus_describe(e,slot,value,charge);
	file_unref(fo);
	return r;
}

// a list as long as one may be, in its extended attribute form
#define ACL_BYTES_MAX posix_acl_xattr_size(PERM_ACL_MAX)

static int set_perm(mm_struct*mm,ipcbus_entry*e,ipcbus_perm*perm,const struct ipcbus_perm_args*a){
	size_t len=(a->flags&IPCBUS_PERM_ACL)?a->acl_len:0;
	perm_cred cred;
	void*acl=NULL;
	int r=0;
	if(len>ACL_BYTES_MAX)return E2BIG;
	if(len&&!(acl=malloc(len)))return ENOMEM;
	if(len)r=mm_copy_from_user(mm,acl,(uintn_t)a->acl,len);
	if(!r){
		perm_cred_current(&cred);
		r=ipcbus_perm_change(e,perm,&cred,a->flags,a->uid,a->gid,a->mode,acl,len);
	}
	free(acl);
	return r;
}

// what the list is written back as, its length even when it does not fit
static int get_perm(mm_struct*mm,ipcbus_entry*e,ipcbus_perm*perm,struct ipcbus_perm_args*a){
	ipcbus_perm copy;
	size_t need=0;
	void*acl=NULL;
	int r=0;
	ipcbus_perm_copy(e,perm,&copy);
	a->flags=0;
	a->uid=copy.uid;
	a->gid=copy.gid;
	a->mode=copy.mode;
	if(copy.acl){
		need=perm_acl_size(copy.acl);
		if(need>a->acl_len)r=ERANGE;
		else if(!(acl=malloc(need)))r=ENOMEM;
		else{
			perm_acl_write(copy.acl,&copy.mode,acl);
			r=mm_copy_to_user(mm,(uintn_t)a->acl,acl,need);
		}
	}
	a->acl_len=(uint32_t)need;
	free(acl);
	ipcbus_perm_fini(&copy);
	return r;
}

// IPCBUS_CTL_GET_PERM and IPCBUS_CTL_SET_PERM on the channel, method or property fd is
static int perm_ctl(mm_struct*mm,int fd,uintn_t op,uintn_t uarg){
	struct ipcbus_perm_args a;
	ipcbus_pvalue**slot;
	ipcbus_charge*charge;
	ipcbus_perm*perm;
	ipcbus_entry*e;
	file*fo;
	int r,w;
	if((r=mm_copy_from_user(mm,&a,uarg,sizeof(a))))return r;
	if(a.reserved)return EINVAL;
	if(!(fo=fd_get(fd)))return EBADF;
	if(!(r=object_of(fo,&e,&slot,&perm,&charge))){
		if(op==IPCBUS_CTL_SET_PERM)r=set_perm(mm,e,perm,&a);
		else{
			r=get_perm(mm,e,perm,&a);
			if((!r||r==ERANGE)&&(w=mm_copy_to_user(mm,uarg,&a,sizeof(a))))r=w;
		}
	}
	file_unref(fo);
	return r;
}

static int property_reader_ctl(mm_struct*mm,int fd,uintn_t uarg){
	struct ipcbus_property_reader_args args;
	ipcbus_property*prop=NULL;
	perm_cred current,bounded;
	file*fo,*process=NULL;
	task*reader=NULL;
	int r=0;
	if((r=mm_copy_from_user(mm,&args,uarg,sizeof(args))))return r;
	if(!(fo=fd_get(fd)))return EBADF;
	if(fo->ops!=&ipcbus_property_ops||!fo->private)r=EBADF;
	else{
		prop=fo->private;
		perm_cred_current(&current);
		bounded=current;
		if(prop->conn){
			current.bus=prop->conn->id;
			if(!ipcbus_conn_cred_bound(prop->conn,&current,&bounded)||bounded.invalid)
				r=EACCES;
		}
	}
	if(r);
	else if(args.bus){
		process=fd_get(args.pidfd);
		reader=process?pidfd_get_task(process):NULL;
		if(!reader||reader->pid!=args.tgid||reader->tgid!=args.tgid)r=EINVAL;
		else if(reader->state==TASK_ZOMBIE||reader->state==TASK_DEAD)r=ESTALE;
		else r=ipcbus_property_set_reader(prop,reader,args.bus);
	}else if(args.pidfd!=-1||args.tgid)r=EINVAL;
	else r=ipcbus_property_set_reader(prop,NULL,0);
	task_put(reader);
	if(process)file_unref(process);
	file_unref(fo);
	return r;
}

static int peer_cgroup(mm_struct*mm,int fd,uintn_t uarg){
	struct ipcbus_peer_cgroup_args a;
	char unit[64],component[64],display[64];
	ipcbus_conn*conn;
	file*bus;
	ipcbus_desc*d;
	cgroup*cg=NULL;
	bool found = false;
	int r;
	if((r=mm_copy_from_user(mm,&a,uarg,sizeof(a))))return -r;
	if(a.kind!=IPCBUS_PEER_UNIT&&a.kind!=IPCBUS_PEER_COMPONENT&&
		a.kind!=IPCBUS_PEER_DISPLAY_COMPONENT)return -EINVAL;
	if(!a.unit||(a.kind!=IPCBUS_PEER_UNIT&&!a.component)||
		(a.kind==IPCBUS_PEER_DISPLAY_COMPONENT&&!a.display))return -EINVAL;
	if((r=mm_copy_str_from_user(mm,unit,(uintn_t)a.unit,sizeof(unit))))return -r;
	if(a.kind!=IPCBUS_PEER_UNIT&&
		(r=mm_copy_str_from_user(mm,component,(uintn_t)a.component,sizeof(component))))return -r;
	if(a.kind==IPCBUS_PEER_DISPLAY_COMPONENT&&
		(r=mm_copy_str_from_user(mm,display,(uintn_t)a.display,sizeof(display))))return -r;
	if(!(bus=bus_get(fd,&conn,&r)))return -r;
	spinlock_lock(&conn->lock);
	d=ipcbus_pool_find_locked(&conn->pool,a.handle);
	if (d && conn->id == a.receiver_bus && d->identity == a.identity) {
		found = true;
		if (d->cgroup)
			cg = cgroup_get(d->cgroup);
	}
	spinlock_unlock(&conn->lock);
	file_unref(bus);
	if (!found)
		return -EINVAL;
	if(!cg)return 0;
	if(a.kind==IPCBUS_PEER_UNIT)r=cgroup_matches_unit(cg,unit);
	else if(a.kind==IPCBUS_PEER_COMPONENT)r=cgroup_matches_component(cg,unit,component);
	else r=cgroup_matches_display_component(cg,unit,display,component);
	cgroup_put(cg);
	return r;
}

static intn_t sys_ipcbus_ctl(uintn_t fd,uintn_t op,uintn_t uarg,uintn_t a3,uintn_t a4,uintn_t a5){
	struct ipcbus_info info;
	mm_struct*mm=current_mm();
	ipcbus_conn*conn;
	file*bus;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -ENOMEM;
	if(op==IPCBUS_CTL_DESCRIBE)return -describe(mm,(int)(intn_t)fd,uarg);
	if(op==IPCBUS_CTL_CALL_AUTHORIZED||op==IPCBUS_CTL_CALL_SUBJECT){
		uint64_t id;
		struct ipcbus_call_subject subject={0};
		if(op==IPCBUS_CTL_CALL_SUBJECT){
			if((r=mm_copy_from_user(mm,&subject,uarg,sizeof(subject))))return -r;
			id=subject.call_id;
			memset(subject.unit,0,sizeof(subject.unit));
		}else if((r=mm_copy_from_user(mm,&id,uarg,sizeof(id))))return -r;
		if(!(bus=bus_get((intn_t)fd,&conn,&r)))return -r;
		subject.call_id=id;
		r=ipcbus_call_authorized(conn,id,op==IPCBUS_CTL_CALL_SUBJECT?&subject:NULL);
		if(!r&&op==IPCBUS_CTL_CALL_SUBJECT)r=mm_copy_to_user(mm,uarg,&subject,sizeof(subject));
		file_unref(bus);
		return -r;
	}
	if(op==IPCBUS_CTL_GET_PERM||op==IPCBUS_CTL_SET_PERM)return -perm_ctl(mm,(int)(intn_t)fd,op,uarg);
	if(op==IPCBUS_CTL_OWNER_BUS){
		struct ipcbus_owner_bus_args a;
		if((r=mm_copy_from_user(mm,&a,uarg,sizeof(a))))return -r;
		file*fo=fd_get((int)(intn_t)fd);
		if(!fo)return -EBADF;
		if(fo->ops!=&ipcbus_property_ops||!fo->private)r=EBADF;
		else r=ipcbus_kproperty_set_owner_bus(fo->private,a.bus);
		file_unref(fo);return -r;
	}
	if(op==IPCBUS_CTL_PEER_BUS){
		struct ipcbus_peer_bus_args a;
		if((r=mm_copy_from_user(mm,&a,uarg,sizeof(a))))return -r;
		file*fo=fd_get((int)(intn_t)fd);
		if(!fo)return -EBADF;
		if(fo->ops!=&ipcbus_property_ops||!fo->private)r=EBADF;
		else r=ipcbus_kproperty_set_peer_bus(fo->private,a.bus);
		file_unref(fo);return -r;
	}
	if(op==IPCBUS_CTL_PROPERTY_READER)return -property_reader_ctl(mm,(int)(intn_t)fd,uarg);
	if(op==IPCBUS_CTL_PATH_RESERVE||op==IPCBUS_CTL_PATH_RELEASE){
		struct ipcbus_path_reserve_args args;
		char path[IPCBUS_PATH_MAX],unit[64];
		if((r=mm_copy_from_user(mm,&args,uarg,sizeof(args))))return -r;
		if((r=ipcbus_copy_path(mm,(uintn_t)args.path,path)))return -r;
		if((r=mm_copy_str_from_user(mm,unit,(uintn_t)args.unit,sizeof(unit))))return -r;
		if(!(bus=bus_get((intn_t)fd,&conn,&r)))return -r;
		if(op==IPCBUS_CTL_PATH_RELEASE)r=ipcbus_path_release(conn,path,unit,args.generation);
		else{
			r=ipcbus_path_reserve(conn,path,unit,&args.generation);
			if(!r)r=mm_copy_to_user(mm,uarg,&args,sizeof(args));
		}
		file_unref(bus);
		return -r;
	}
	if(op==IPCBUS_CTL_PATH_BIND){
		struct ipcbus_path_bind_args args;
		char path[IPCBUS_PATH_MAX];
		ipcbus_conn*recipient;
		file*target;
		if((r=mm_copy_from_user(mm,&args,uarg,sizeof(args))))return -r;
		if(args.reserved)return -EINVAL;
		if((r=ipcbus_copy_path(mm,(uintn_t)args.path,path)))return -r;
		if(!(bus=bus_get((intn_t)fd,&conn,&r)))return -r;
		if(!(target=bus_get(args.recipient,&recipient,&r))){file_unref(bus);return -r;}
		r=ipcbus_path_bind(conn,recipient,path,args.lease_bus,args.generation);
		file_unref(target);
		file_unref(bus);
		return -r;
	}
	if(op==IPCBUS_CTL_ACTIVATE_FAILED){
		char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
		struct ipcbus_activate_failed f;
		file*fo;
		if((r=mm_copy_from_user(mm,&f,uarg,sizeof(f))))return -r;
		if(f.reserved||f.error<=0)return -EINVAL;
		if((r=ipcbus_copy_names(mm,(uintn_t)f.path,(uintn_t)f.name,path,name)))return -r;
		if(!(fo=fd_get((int)(intn_t)fd)))return -EBADF;
		if(fo->ops!=&ipcbus_sub_ops||!fo->private)r=EBADF;
		else r=ipcbus_activation_failed(fo->private,path,name,f.error);
		file_unref(fo);
		return -r;
	}
	if(op==IPCBUS_CTL_METHOD_OWNER){
		file*fo=fd_get((int)(intn_t)fd);
		intn_t owns;
		if(!fo)return -EBADF;
		owns=fo->ops==&ipcbus_method_ops&&fo->private?ipcbus_method_owns(fo->private):-EBADF;
		file_unref(fo);
		return owns;
	}
	if(op==IPCBUS_CTL_PROPERTY_FLAGS){
		file*fo=fd_get((int)(intn_t)fd);
		perm_cred current,bounded;
		uint32_t flags;
		if(!fo)return -EBADF;
		if(fo->ops!=&ipcbus_property_ops||!fo->private)r=EBADF;
		else if(!(r=mm_copy_from_user(mm,&flags,uarg,sizeof(flags)))){
			ipcbus_property*prop=fo->private;
			perm_cred_current(&current);
			bounded=current;
			if(prop->conn){
				current.bus=prop->conn->id;
				if(!ipcbus_conn_cred_bound(prop->conn,&current,&bounded)||
					bounded.invalid)r=EACCES;
			}
			if(!r)r=ipcbus_property_set_flags_cred(prop,flags,&bounded);
		}
		file_unref(fo);
		return -r;
	}
	if(op==IPCBUS_CTL_PEER_CGROUP)return peer_cgroup(mm,(int)(intn_t)fd,uarg);
	if(op!=IPCBUS_CTL_INFO)return -EINVAL;
	if(!(bus=bus_get((intn_t)fd,&conn,&r)))return -r;
	ipcbus_conn_info(conn,&info);
	file_unref(bus);
	return -mm_copy_to_user(mm,uarg,&info,sizeof(info));
}

REGISTER_SYSCALL(ipcbus_create,SYS_ipcbus_create,"ipcbus_create",sys_ipcbus_create);
REGISTER_SYSCALL(ipcbus_channel,SYS_ipcbus_channel,"ipcbus_channel",sys_ipcbus_channel);
REGISTER_SYSCALL(ipcbus_subscribe,SYS_ipcbus_subscribe,"ipcbus_subscribe",sys_ipcbus_subscribe);
REGISTER_SYSCALL(ipcbus_send,SYS_ipcbus_send,"ipcbus_send",sys_ipcbus_send);
REGISTER_SYSCALL(ipcbus_method,SYS_ipcbus_method,"ipcbus_method",sys_ipcbus_method);
REGISTER_SYSCALL(ipcbus_call,SYS_ipcbus_call,"ipcbus_call",sys_ipcbus_call);
REGISTER_SYSCALL(ipcbus_call_async,SYS_ipcbus_call_async,"ipcbus_call_async",sys_ipcbus_call_async);
REGISTER_SYSCALL(ipcbus_reply,SYS_ipcbus_reply,"ipcbus_reply",sys_ipcbus_reply);
REGISTER_SYSCALL(ipcbus_recv,SYS_ipcbus_recv,"ipcbus_recv",sys_ipcbus_recv);
REGISTER_SYSCALL(ipcbus_ctl,SYS_ipcbus_ctl,"ipcbus_ctl",sys_ipcbus_ctl);
REGISTER_SYSCALL(ipcbus_property,SYS_ipcbus_property,"ipcbus_property",sys_ipcbus_property);
REGISTER_SYSCALL(ipcbus_property_get,SYS_ipcbus_property_get,"ipcbus_property_get",sys_ipcbus_property_get);
REGISTER_SYSCALL(ipcbus_property_set,SYS_ipcbus_property_set,"ipcbus_property_set",sys_ipcbus_property_set);
REGISTER_SYSCALL(ipcbus_property_set_many,SYS_ipcbus_property_set_many,"ipcbus_property_set_many",sys_ipcbus_property_set_many);
