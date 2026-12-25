/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS for kernel code
 *
 * The same objects as the system calls use, held by pointer: kernel code
 * has no descriptors, so nothing here creates one.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<kernel/task/handoff.h>
#include<kernel/security/commoncap.h>
#include<kernel/mm/memory.h>

/* A large message needs no run of pages, only the kernel reads and writes it. */
void*ipcbus_buffer_alloc(size_t size){return kvmalloc(size);}
void ipcbus_buffer_free(void*buffer){kvfree(buffer);}

ipcbus_kpublication*ipcbus_kpublication_new(const char*service,mm_struct*mm){
	ipcbus_kpublication*pub=zalloc(sizeof(*pub));
	if(!pub)return NULL;
	pub->refs=1;
	if(mm)pub->mm=mm_ref(mm);
	if(service)strlcpy(pub->service,service,sizeof(pub->service));
	return pub;
}

ipcbus_kpublication*ipcbus_kpublication_get(ipcbus_kpublication*pub){
	if(pub)__atomic_add_fetch(&pub->refs,1,__ATOMIC_RELAXED);
	return pub;
}

void ipcbus_kpublication_put(ipcbus_kpublication*pub){
	if(!pub||__atomic_sub_fetch(&pub->refs,1,__ATOMIC_ACQ_REL))return;
	while(pub->count)ipcbus_entry_put(pub->entries[--pub->count]);
	if(pub->mm)mm_unref(pub->mm);
	free(pub);
}

void ipcbus_kpublication_add(ipcbus_kpublication*pub,ipcbus_entry*entry){
	pub->entries[pub->count++]=ipcbus_entry_ref(entry);
}

static void publication_announce(ipcbus_kpublication*pub){
	for(unsigned i=0;i<pub->count;i++){
		ipcbus_entry*e=pub->entries[i];
		spinlock_lock(&e->lock);
		const ipcbus_perm*perm=ipcbus_entry_perm_locked(e);
		if(perm&&perm->publication==pub)ipcbus_entry_changed_perm_locked(e,true,perm);
		spinlock_unlock(&e->lock);
		ipcbus_entry_put(e);
	}
	pub->count=0;
}

void ipcbus_kpublication_open(ipcbus_kpublication*pub){
	__atomic_store_n(&pub->open,true,__ATOMIC_RELEASE);
	publication_announce(pub);
}

int ipcbus_kpublication_reply(ipcbus_kpublication*pub,ipcbus_kcall*call){
	ipcbus_conn*conn=call->caller;
	if(!conn||call->stage!=IPCBUS_REPLY_STAGED)return EINVAL;
	spinlock_lock(&conn->lock);
	int error=ipcbus_kcall_cancelled(call)?ECONNRESET:0;
	if(!error)__atomic_store_n(&pub->open,true,__ATOMIC_RELEASE);
	spinlock_unlock(&conn->lock);
	if(!error){
		call->fd_flags|=IPCBUS_CLOEXEC;
		ipcbus_kcall_reply_commit(call);
		publication_announce(pub);
	}
	return error;
}

int ipcbus_kchannel_create(const char*path,const char*name,ipcbus_kchannel**out){
	return ipcbus_kchannel_create_mode(path,name,0444,out);
}

int ipcbus_kchannel_create_mode(const char*path,const char*name,uint32_t mode,ipcbus_kchannel**out){
	return ipcbus_kchannel_create_mode_bus(path,name,mode,0,out);
}

int ipcbus_kchannel_create_mode_bus(const char*path,const char*name,uint32_t mode,
	uint64_t owner_bus,ipcbus_kchannel**out){
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name)))return r;
	return ipcbus_channel_create_bus(NULL,path,name,mode,owner_bus,out);
}

int ipcbus_kchannel_create_cap(const char*path,const char*name,uint32_t mode,unsigned cap,ipcbus_kchannel**out){
	int r;
	if(!out||cap>=64)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name)))return r;
	return ipcbus_channel_create_cap(path,name,mode,cap,out);
}

int ipcbus_kchannel_send(ipcbus_kchannel*ch,const void*data,size_t len){
	return ipcbus_kchannel_send_to(ch,0,data,len);
}

int ipcbus_kchannel_send_checked(ipcbus_kchannel*ch,const void*data,size_t len,
	int(*check)(const ipcbus_kread*read)){
	ipcbus_value_check_info info={0};
	ipcbus_msg msg={.type=IPCBUS_MSG_EVENT,.data={.kptr=data,.len=len},
		.access_check=check};
	int r;
	if(!ch||!check||(len&&!data))return EINVAL;
	if((r=ipcbus_value_check(data,len,&info)))return r;
	return ipcbus_channel_send(ch,&msg);
}

int ipcbus_kchannel_send_checked_seq(ipcbus_kchannel*ch,const void*data,
	size_t len,uint64_t seq,int(*check)(const ipcbus_kread*read)){
	ipcbus_value_check_info info={0};
	ipcbus_msg msg={.type=IPCBUS_MSG_EVENT,.data={.kptr=data,.len=len},
		.access_check=check,.seq=seq,.supplied_seq=true};
	int r;
	if(!ch||!check||(len&&!data))return EINVAL;
	if((r=ipcbus_value_check(data,len,&info)))return r;
	return ipcbus_channel_send(ch,&msg);
}

bool ipcbus_kchannel_listening(ipcbus_kchannel*ch){
	return ch&&ipcbus_entry_listening(ch->entry);
}

bool ipcbus_kproperty_listening(ipcbus_kproperty*prop){
	return prop&&ipcbus_entry_listening(prop->entry);
}

bool ipcbus_kproperty_maybe_listening(ipcbus_kproperty*prop){
	return prop&&ipcbus_entry_maybe_listening(prop->entry);
}

#ifdef CONFIG_SELFTEST
void ipcbus_test_kproperty_locked(ipcbus_kproperty*prop,void(*fn)(void)){
	spinlock_lock(&prop->entry->lock);
	fn();
	spinlock_unlock(&prop->entry->lock);
}
#endif

int ipcbus_kchannel_send_to(ipcbus_kchannel*ch,uint64_t bus,const void*data,size_t len){
	return ipcbus_kchannel_send_files(ch,bus,data,len,NULL,0);
}

int ipcbus_kchannel_send_files(ipcbus_kchannel*ch,uint64_t bus,const void*data,size_t len,file*const*files,size_t nfiles){
	ipcbus_value_check_info info={.nfds=(uint32_t)nfiles};
	ipcbus_msg msg={
		.type=IPCBUS_MSG_EVENT,
		.data={.kptr=data,.len=len},
		.files=files,
		.nfiles=(uint16_t)nfiles,
		.to=bus,
	};
	int r;
	if(!ch||(len&&!data)||(nfiles&&!files)||nfiles>IPCBUS_MAX_FDS)return EINVAL;
	// kernel code is trusted with its descriptors, not with the format
	if((r=ipcbus_value_check(data,len,&info)))return r;
	return ipcbus_channel_send(ch,&msg);
}

void ipcbus_kchannel_destroy(ipcbus_kchannel*ch){
	ipcbus_channel_destroy(ch);
}

void ipcbus_kchannel_revoke(ipcbus_kchannel*ch){
	ipcbus_channel_revoke(ch);
}

int ipcbus_kmethod_create(const char*path,const char*name,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_ex(path,name,0,fn,priv,out);
}

int ipcbus_kmethod_create_ex(const char*path,const char*name,uint32_t flags,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_mode(path,name,flags,0700,fn,priv,out);
}

int ipcbus_kmethod_create_mode_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_group_bus(path,name,flags,0,mode,owner_bus,fn,priv,out);
}

int ipcbus_kmethod_create_group_bus(const char*path,const char*name,uint32_t flags,gid_t gid,
	uint32_t mode,uint64_t owner_bus,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	int r;
	if(!out||!fn)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name)))return r;
	return ipcbus_method_create_group(NULL,NULL,path,name,0,flags,mode,gid,owner_bus,fn,priv,out);
}

int ipcbus_kmethod_create_mode(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_mode_bus(path,name,flags,mode,0,fn,priv,out);
}

int ipcbus_kmethod_create_group(const char*path,const char*name,uint32_t flags,gid_t gid,
	uint32_t mode,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	return ipcbus_kmethod_create_group_bus(path,name,flags,gid,mode,0,fn,priv,out);
}

void ipcbus_kmethod_destroy(ipcbus_kmethod*m){
	if(m)ipcbus_method_destroy(m);
}

// a value from kernel memory, checked all the same
static int kernel_value(const void*data,size_t len,ipcbus_pvalue**out){
	ipcbus_src src={.kptr=data,.len=len};
	ipcbus_sender kernel={0};
	if(len&&!data)return EINVAL;
	return ipcbus_pvalue_new(&src,&kernel,out);
}

// a description from kernel code, len 0 to take it away
static int kernel_describe(ipcbus_entry*e,ipcbus_pvalue**slot,const void*data,size_t len){
	ipcbus_pvalue*value=NULL;
	int r;
	if(len&&(r=kernel_value(data,len,&value)))return r;
	return ipcbus_describe(e,slot,value,NULL);
}

int ipcbus_kchannel_describe(ipcbus_kchannel*ch,const void*data,size_t len){
	if(!ch)return EINVAL;
	return kernel_describe(ch->entry,&ch->desc,data,len);
}

int ipcbus_kmethod_describe(ipcbus_kmethod*m,const void*data,size_t len){
	if(!m)return EINVAL;
	return kernel_describe(m->entry,&m->desc,data,len);
}

int ipcbus_kproperty_describe(ipcbus_kproperty*prop,const void*data,size_t len){
	if(!prop)return EINVAL;
	return kernel_describe(prop->entry,&prop->desc,data,len);
}

int ipcbus_kproperty_create(const char*path,const char*name,uint32_t flags,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out){
	return ipcbus_kproperty_create_mode(path,name,flags,
		flags&IPCBUS_PROP_READONLY?0444:0644,data,len,review,priv,out);
}

int ipcbus_kproperty_create_mode(const char*path,const char*name,uint32_t flags,uint32_t mode,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out){
	ipcbus_pvalue*value;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name))||(r=kernel_value(data,len,&value)))return r;
	return ipcbus_property_create(NULL,NULL,path,name,0,flags,mode,value,review,priv,out);
}

int ipcbus_kproperty_create_mode_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,const void*data,size_t len,ipcbus_kproperty_review_fn review,void*priv,ipcbus_kproperty**out){
	ipcbus_pvalue*value;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name))||(r=kernel_value(data,len,&value)))return r;
	return ipcbus_property_create_reader(path,name,flags,mode,owner_bus,value,review,NULL,priv,false,out);
}

int ipcbus_kproperty_create_bus(const char*path,const char*name,uint64_t owner_bus,const void*data,size_t len,ipcbus_kproperty**out){
	ipcbus_pvalue*value;
	int r;
	if(!out||!owner_bus)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name))||(r=kernel_value(data,len,&value)))return r;
	return ipcbus_property_create_reader(path,name,IPCBUS_PROP_READONLY,0444,owner_bus,value,NULL,NULL,NULL,false,out);
}

static int kproperty_create_lazy(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,bool per_caller,ipcbus_kproperty**out){
	ipcbus_writer w;
	ipcbus_pvalue*value;
	const void*data;
	size_t len;
	int r;
	if(!out||!read)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name)))return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_null(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=kernel_value(data,len,&value);
	ipcbus_writer_fini(&w);
	return r?r:ipcbus_property_create_reader(path,name,flags,mode,owner_bus,value,review,read,priv,per_caller,out);
}

int ipcbus_kproperty_create_lazy_bus(const char*path,const char*name,uint32_t flags,uint32_t mode,uint64_t owner_bus,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out){
	return kproperty_create_lazy(path,name,flags,mode,owner_bus,review,read,priv,false,out);
}

int ipcbus_kproperty_create_lazy(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out){
	return ipcbus_kproperty_create_lazy_bus(path,name,flags,mode,0,review,read,priv,out);
}

int ipcbus_kproperty_create_lazy_per_caller(const char*path,const char*name,uint32_t flags,uint32_t mode,ipcbus_kproperty_review_fn review,ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**out){
	return kproperty_create_lazy(path,name,flags,mode,0,review,read,priv,true,out);
}

void ipcbus_kproperty_set_per_caller(ipcbus_kproperty*prop,bool per_caller){
	if(prop)__atomic_store_n(&prop->per_caller,per_caller,__ATOMIC_RELEASE);
}

int ipcbus_kproperty_read(ipcbus_kproperty*prop,ipcbus_writer*w){
	if(!prop||!w)return EINVAL;
	int r=security_ipcbus_property_read(NULL,prop->entry);
	if(r)return r;
	spinlock_lock(&prop->entry->lock);
	ipcbus_pvalue*value=ipcbus_pvalue_get(prop->value);
	spinlock_unlock(&prop->entry->lock);
	if(!value)return ENOENT;
	r=ipcbus_property_refresh(prop,&value,NULL);
	if(!r)r=ipcbus_write_view(w,ipcbus_view_root(value->data,value->len,NULL));
	ipcbus_pvalue_put(value);
	return r;
}

bool ipcbus_kproperty_same(ipcbus_kproperty*prop,const void*data,size_t len){
	if(!prop||(!data&&len))return false;
	spinlock_lock(&prop->entry->lock);
	bool same=prop->value&&prop->value->len==len&&
		(len==0||memcmp(prop->value->data,data,len)==0);
	spinlock_unlock(&prop->entry->lock);
	return same;
}

// what kernel code may change of its own objects: everything
static int kernel_perm(ipcbus_entry*e,ipcbus_perm*perm,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len){
	uint32_t flags=IPCBUS_PERM_OWNER|IPCBUS_PERM_GROUP|IPCBUS_PERM_MODE|IPCBUS_PERM_ACL;
	if(acl_len&&!acl)return EINVAL;
	// a list sets the permission bits itself
	if(acl_len)flags&=~IPCBUS_PERM_MODE;
	return ipcbus_perm_change(e,perm,NULL,flags,uid,gid,mode,acl,acl_len);
}

int ipcbus_kchannel_set_perm(ipcbus_kchannel*ch,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len){
	if(!ch)return EINVAL;
	return kernel_perm(ch->entry,&ch->perm,uid,gid,mode,acl,acl_len);
}

int ipcbus_kmethod_set_perm(ipcbus_kmethod*m,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len){
	if(!m)return EINVAL;
	return kernel_perm(m->entry,&m->perm,uid,gid,mode,acl,acl_len);
}

int ipcbus_kmethod_create_service(const char*path,const char*name,const char*unit,ipcbus_kmethod_fn fn,void*priv,ipcbus_kmethod**out){
	if(!out||!fn||!unit||!unit[0]||strlen(unit)>=64)return EINVAL;
	*out=NULL;
	int r=ipcbus_check_names(path,name);
	if(!r)r=ipcbus_method_create_service(path,name,unit,fn,priv,out);
	return r;
}

int ipcbus_kproperty_set_perm(ipcbus_kproperty*prop,uid_t uid,gid_t gid,uint32_t mode,const void*acl,size_t acl_len){
	if(!prop)return EINVAL;
	return kernel_perm(prop->entry,&prop->perm,uid,gid,mode,acl,acl_len);
}

static int kernel_bind_devfs_acl(ipcbus_entry*entry,ipcbus_perm*perm,
	devfs_acl*acl,uint32_t want){
	int r=0;
	if(!entry||!perm||!acl||want&~(PERM_READ|PERM_WRITE))return EINVAL;
	spinlock_lock(&entry->lock);
	if(perm->device_acl)r=EBUSY;
	else{
		perm->device_acl=devfs_acl_get(acl);
		perm->device_want=want;
	}
	spinlock_unlock(&entry->lock);
	return r;
}

int ipcbus_kmethod_bind_devfs_acl(ipcbus_kmethod*m,devfs_acl*acl,uint32_t want){
	if(!m||!want)return EINVAL;
	return kernel_bind_devfs_acl(m->entry,&m->perm,acl,want);
}

int ipcbus_kproperty_bind_devfs_acl(ipcbus_kproperty*prop,devfs_acl*acl){
	if(!prop)return EINVAL;
	return kernel_bind_devfs_acl(prop->entry,&prop->perm,acl,0);
}

int ipcbus_kchannel_bind_devfs_acl(ipcbus_kchannel*ch,devfs_acl*acl){
	if(!ch)return EINVAL;
	return kernel_bind_devfs_acl(ch->entry,&ch->perm,acl,0);
}

int ipcbus_kproperty_set(ipcbus_kproperty*prop,const void*data,size_t len){
	ipcbus_pvalue*value;
	uint64_t version;
	int32_t status;
	int r;
	if(!prop)return EINVAL;
	if((r=kernel_value(data,len,&value)))return r;
	return ipcbus_property_write(prop,value,true,NULL,NULL,0,&status,&version);
}

int ipcbus_kproperty_set_many(ipcbus_kproperty*const*props,const void*const*data,const size_t*len,size_t n){
	ipcbus_property*owned[IPCBUS_PROP_MANY_MAX];
	ipcbus_pvalue*values[IPCBUS_PROP_MANY_MAX]={0};
	int r=0;
	if(!props||!data||!len||!n||n>IPCBUS_PROP_MANY_MAX)return EINVAL;
	for(size_t i=0;i<n&&!r;i++){
		if(!(owned[i]=props[i]))r=EINVAL;
		else r=kernel_value(data[i],len[i],&values[i]);
	}
	if(!r)return ipcbus_property_write_many(owned,values,n,true,NULL);
	for(size_t i=0;i<n;i++)ipcbus_pvalue_put(values[i]);
	return r;
}

int ipcbus_kproperty_set_flags(ipcbus_kproperty*prop,uint32_t flags){
	if(!prop)return EINVAL;
	return ipcbus_property_set_flags(prop,flags);
}

int ipcbus_kproperty_set_reader(ipcbus_kproperty*prop,ipcbus_kproperty_read_fn read,void*priv){
	if(!prop||prop->conn)return EINVAL;
	mutex_lock_uninterruptible(&prop->read_lock);
	spinlock_lock(&prop->read_state);
	prop->read=read;
	prop->read_priv=priv;
	spinlock_unlock(&prop->read_state);
	mutex_unlock(&prop->read_lock);
	return 0;
}

void ipcbus_kproperty_destroy(ipcbus_kproperty*prop){
	ipcbus_property_destroy(prop);
}

int ipcbus_kchannel_set_owner_bus(ipcbus_kchannel*ch,uint64_t bus){
	if(!ch)return EINVAL;
	ipcbus_entry_bind(ch->entry,&ch->perm,bus);
	return 0;
}

int ipcbus_kmethod_set_owner_bus(ipcbus_kmethod*m,uint64_t bus){
	if(!m)return EINVAL;
	ipcbus_entry_bind(m->entry,&m->perm,bus);
	return 0;
}

int ipcbus_kproperty_set_owner_bus(ipcbus_kproperty*prop,uint64_t bus){
	if(!prop)return EINVAL;
	ipcbus_entry_bind(prop->entry,&prop->perm,bus);
	return 0;
}

int ipcbus_kproperty_set_peer_bus(ipcbus_kproperty*prop,uint64_t bus){
	if(!prop)return EINVAL;
	spinlock_lock(&prop->entry->lock);
	prop->perm.peer_bus=bus;
	spinlock_unlock(&prop->entry->lock);
	return 0;
}

int ipcbus_kproperty_get(const char*path,const char*name,void*buf,size_t cap,size_t*len,uint64_t*version){
	ipcbus_pvalue*value;
	int r;
	if((cap&&!buf)||!len||(uintptr_t)buf&7)return EINVAL;
	*len=0;
	if((r=ipcbus_check_names(path,name))||(r=ipcbus_property_lookup(path,name,NULL,0,NULL,&value)))return r;
	*len=value->len;
	if(version)*version=value->version;
	if(value->len>cap)r=EMSGSIZE;
	else memcpy(buf,value->data,value->len);
	ipcbus_pvalue_put(value);
	return r;
}

int ipcbus_kproperty_write(const char*path,const char*name,const void*data,size_t len,int timeout_ms,int32_t*status){
	ipcbus_property*prop;
	ipcbus_pvalue*value;
	uint64_t version;
	int32_t none;
	int r;
	if((r=ipcbus_check_names(path,name)))return r;
	if((r=ipcbus_property_lookup(path,name,NULL,0,&prop,NULL)))return r;
	if(!(r=kernel_value(data,len,&value)))
		r=ipcbus_property_write(prop,value,false,NULL,NULL,timeout_ms,status?:&none,&version);
	ipcbus_property_put(prop);
	return r;
}

ipcbus_view ipcbus_kcall_request(const ipcbus_kcall*call){
	return ipcbus_view_root(call->req,call->req_len,NULL);
}

/*
 * Answer once with a value. A user caller whose buffer is too small gets
 * the answer in its pool, as from any other method; a kernel caller gets
 * EMSGSIZE and the size it would have needed.
 */
static int kcall_answer(ipcbus_kcall*call,const void*buf,size_t len,uint16_t flags,file*const*files,size_t nfiles);

int ipcbus_kcall_reply(ipcbus_kcall*call,const void*buf,size_t len){
	return kcall_answer(call,buf,len,0,NULL,0);
}

int ipcbus_kcall_reply_files(ipcbus_kcall*call,const void*buf,size_t len,file*const*files,size_t nfiles){
	return kcall_answer(call,buf,len,0,files,nfiles);
}

void ipcbus_kcall_set_reply_fd_flags(ipcbus_kcall*call,uint32_t flags){
	if(call)call->fd_flags|=flags&IPCBUS_CLOEXEC;
}

/*
 * Stage a synchronous answer: every step that can fail happens here, so the
 * commit that publishes the answer and installs its files cannot fail.
 */
int ipcbus_kcall_reply_stage(ipcbus_kcall*call,const void*buf,size_t len,file*const*files,size_t nfiles){
	ipcbus_value_check_info info={.nfds=(uint32_t)nfiles};
	uint8_t*copy;
	int r;
	if(!call||call->replied||call->stage!=IPCBUS_REPLY_NONE||(len&&!buf)||
		(nfiles&&!files)||nfiles>IPCBUS_MAX_FDS)return EINVAL;
	if(len>call->cap)return EMSGSIZE;
	if((r=ipcbus_value_check(buf,len,&info)))return r;
	if(call->kreply){
		/* A kernel caller: prepare into its own answer buffer. */
		if(nfiles){
			if(!(copy=malloc(len?len:1)))return ENOMEM;
			memcpy(copy,buf,len);
			if((r=ipcbus_prepare(copy,len,files,(uint16_t)nfiles,call->reply_files))){
				free(copy);
				return r;
			}
			memcpy(call->kreply,copy,len);
			free(copy);
			call->reply_nfiles=(uint16_t)nfiles;
		}else if(len)memcpy(call->kreply,buf,len);
		call->stage=IPCBUS_REPLY_STAGED;
		call->staged_len=len;
		call->staged_nfiles=(uint16_t)nfiles;
		return 0;
	}
	if(!call->mm||call->to_pool||call->noreply)return ENOTSUP;
	/* Every staged descriptor must reach the caller: a truncated set would
	 * leave the answer describing files it never installed. */
	if(nfiles>call->fds_cap)return EMSGSIZE;
	for(size_t i=0;i<nfiles;i++)if((r=security_file_receive(files[i])))return r;
	if(!(copy=malloc(len?len:1)))return ENOMEM;
	memcpy(copy,buf,len);
	if((r=ipcbus_prepare(copy,len,files,(uint16_t)nfiles,call->reply_files))){
		free(copy);
		return r;
	}
	if((r=mm_copy_to_user(call->mm,call->ureply,copy,len))){
		ipcbus_files_put(call->reply_files,nfiles);
		free(copy);
		return r;
	}
	call->nslots=ipcbus_files_reserve(nfiles,call->slots);
	if(call->nslots!=nfiles){
		ipcbus_files_unreserve(call->slots,call->nslots);
		call->nslots=0;
		ipcbus_files_put(call->reply_files,nfiles);
		free(copy);
		return EMFILE;
	}
	if((r=mm_copy_to_user(call->mm,call->ufds,call->slots,
		call->nslots*sizeof(call->slots[0])))){
		ipcbus_files_unreserve(call->slots,call->nslots);
		call->nslots=0;
		ipcbus_files_put(call->reply_files,nfiles);
		free(copy);
		return r;
	}
	call->staged=copy;
	call->stage=IPCBUS_REPLY_STAGED;
	call->staged_len=len;
	call->staged_nfiles=(uint16_t)nfiles;
	return 0;
}

/*
 * Drop a staged answer that will never be committed: the descriptor
 * numbers go back, the prepared files are put and the bytes are freed,
 * exactly once. A committed answer belongs to the caller and is untouched.
 */
void ipcbus_kcall_reply_discard(ipcbus_kcall*call){
	if(!call||call->stage!=IPCBUS_REPLY_STAGED)return;
	if(call->nslots){
		ipcbus_files_unreserve(call->slots,call->nslots);
		call->nslots=0;
	}
	ipcbus_files_put(call->reply_files,call->staged_nfiles);
	call->reply_nfiles=0;
	call->staged_nfiles=0;
	call->staged_len=0;
	free(call->staged);
	call->staged=NULL;
	call->stage=IPCBUS_REPLY_NONE;
}

/*
 * The commit point: it only places prepared files into taken numbers and
 * publishes bytes already in the caller, none of which can fail. A caller
 * that never reaches it has its staged answer discarded on return.
 */
void ipcbus_kcall_reply_commit(ipcbus_kcall*call){
	if(!call||call->stage!=IPCBUS_REPLY_STAGED||call->replied)return;
	if(!call->kreply){
		/* The stage reserved one number per prepared file, all or
		 * none: a partial set would describe files it never installs. */
		if(WARN_ON(call->nslots!=call->staged_nfiles))return;
		ipcbus_files_place(call->reply_files,call->staged_nfiles,call->slots,
			call->nslots,call->fd_flags);
		call->installed_nfds=(uint32_t)call->nslots;
		call->reply_nfiles=0;
		call->staged_nfiles=0;
		call->nslots=0;
	}
	call->reply_len=call->staged_len;
	call->reply_flags=0;
	call->reply_error=0;
	call->replied=true;
	/* The caller now owns the installed numbers and files. */
	call->stage=IPCBUS_REPLY_COMMITTED;
	free(call->staged);
	call->staged=NULL;
}

int ipcbus_kcall_reply_error(ipcbus_kcall*call,const char*name,const char*message){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!name||!*name)return EINVAL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"error");
	ipcbus_write_string(&w,name);
	if(message){
		ipcbus_write_key(&w,"message");
		ipcbus_write_string(&w,message);
	}
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=kcall_answer(call,data,len,IPCBUS_MSGF_ERROR,NULL,0);
	ipcbus_writer_fini(&w);
	return r;
}

/*
 * A short answer to a kernel caller, as a client's: from a copy whose SHM
 * values are made windows, kept for whoever asked to look at them.
 */
static int kcall_answer_kernel(ipcbus_kcall*call,const void*buf,size_t len,file*const*files,uint16_t nfiles){
	uint8_t*copy;
	int r=0;
	if(!nfiles){
		memcpy(call->kreply,buf,len);
		return 0;
	}
	if(!(copy=malloc(len)))return ENOMEM;
	memcpy(copy,buf,len);
	if(!(r=ipcbus_prepare(copy,len,files,nfiles,call->reply_files))){
		call->reply_nfiles=nfiles;
		memcpy(call->kreply,copy,len);
	}
	free(copy);
	return r;
}

/*
 * A short answer to a user caller, straight into its buffer: with
 * descriptors, from a copy whose SHM values are made the caller's windows.
 */
static int kcall_answer_inline(ipcbus_kcall*call,const void*buf,size_t len,file*const*files,uint16_t nfiles){
	uint8_t*copy=NULL;
	int r;
	if(nfiles){
		if(!(copy=malloc(len)))return ENOMEM;
		memcpy(copy,buf,len);
		if((r=ipcbus_prepare(copy,len,files,nfiles,call->reply_files))){
			free(copy);
			return r;
		}
		call->reply_nfiles=nfiles;
		buf=copy;
	}
	if(len&&(r=mm_copy_to_user(call->mm,call->ureply,buf,len))){
		ipcbus_files_put(call->reply_files,call->reply_nfiles);
		call->reply_nfiles=0;
		// the caller's buffer took none of it, which the caller is told, as a bus method's is
		call->reply_error=r;
	}
	free(copy);
	return r;
}

/*
 * An answer in the caller's pool. Its descriptors go with the REPLY of an
 * asynchronous call, and back with the call itself for a synchronous one.
 */
static int kcall_answer_spill(ipcbus_kcall*call,const void*buf,size_t len,uint16_t flags,file*const*files,uint16_t nfiles){
	ipcbus_conn*caller=call->caller;
	file*prepared[IPCBUS_MAX_FDS];
	ipcbus_msg msg={
		.type=IPCBUS_MSG_REPLY,
		.flags=flags,
		.cookie=call->cookie,
		.data={.kptr=buf,.len=len},
		.nfiles=call->to_pool?nfiles:0,
	};
	int r;
	// EMSGSIZE when the pool could never hold it, ENOBUFS while it is full
	if((r=ipcbus_conn_spill(caller,&msg,buf,&call->spill))){
		call->reply_error=r;
		return r;
	}
	if(!nfiles)return 0;
	if(!(r=ipcbus_prepare(ipcbus_conn_payload(caller,call->spill),len,files,nfiles,call->to_pool?prepared:call->reply_files))){
		if(!call->to_pool){
			call->reply_nfiles=nfiles;
			return 0;
		}
		if((r=ipcbus_conn_attach(caller,call->spill,prepared,nfiles)))call->reply_error=r;
		ipcbus_files_put(prepared,nfiles);
		if(!r)return 0;
	}
	ipcbus_conn_drop(caller,call->spill);
	call->spill=NULL;
	return r;
}

static int kcall_answer(ipcbus_kcall*call,const void*buf,size_t len,uint16_t flags,file*const*files,size_t nfiles){
	ipcbus_value_check_info info={.nfds=(uint32_t)nfiles};
	int r=0;
	if(call->replied)return EALREADY;
	/* An answer already staged is committed, never replaced: replacing it
	 * would strand the descriptor numbers it took. */
	if(call->stage!=IPCBUS_REPLY_NONE)return EALREADY;
	if((len&&!buf)||(nfiles&&!files)||nfiles>IPCBUS_MAX_FDS)return EINVAL;
	if((r=ipcbus_value_check(buf,len,&info)))return r;
	if(call->about&&!call->secret){
		ipcbus_msg msg={.type=IPCBUS_MSG_REPLY,.flags=flags,.data={.len=len}};
		ipcbus_monitor(call->about,&msg,buf);
	}
	call->reply_flags=flags;
	call->reply_len=len;
	// nobody waits for it
	if(call->noreply){
		call->replied=true;
		return 0;
	}
	if(len<=call->cap&&!call->to_pool){
		// a kernel caller has no table to take descriptors into
		if(call->kreply){
			if((r=kcall_answer_kernel(call,buf,len,files,(uint16_t)nfiles)))return r;
		}else if((r=kcall_answer_inline(call,buf,len,files,(uint16_t)nfiles)))return r;
	}else if(call->caller&&!call->caller->kernel){
		if((r=kcall_answer_spill(call,buf,len,flags,files,(uint16_t)nfiles)))return r;
	}else return EMSGSIZE;
	// an answer that went is the answer, whatever one tried before it could not
	call->reply_error=0;
	call->replied=true;
	return 0;
}

file*const*ipcbus_kcall_files(const ipcbus_kcall*call){
	return call?call->files:NULL;
}

size_t ipcbus_kcall_nfiles(const ipcbus_kcall*call){
	return call?call->nfiles:0;
}

void ipcbus_kcall_read(const ipcbus_kcall*call,ipcbus_kread*out){
	*out=(ipcbus_kread){.kernel=true};
	if(!call)return;
	if(call->read){*out=*call->read;return;}
	out->uid=call->who.uid;
	out->gid=call->who.gid;
	out->ngroups=MIN(call->who.ngroups,(uint32_t)IPCBUS_MAX_GROUPS);
	if(out->ngroups)memcpy(out->groups,call->who.groups,
		out->ngroups*sizeof(*out->groups));
	out->pid=call->who.pid;
	out->tgid=call->who.tgid;
	out->bus=call->who.bus;
	out->kernel=!call->who.pid;
}

void ipcbus_kcall_creds(const ipcbus_kcall*call,uid_t*uid,gid_t*gid){
	if(uid)*uid=call->who.uid;
	if(gid)*gid=call->who.gid;
}

bool ipcbus_kcall_capable(const ipcbus_kcall*call,uint32_t cap){
	if(!call||cap>NS_CAP_LAST)return false;
	if(!call->who.pid)return !call->cred||perm_capable(call->cred,cap);
	if(!call->who.initial_user_namespace)return false;
	if(call->cred)return perm_capable(call->cred,cap);
	return (call->who.caps&(UINT64_C(1)<<cap))!=0;
}

struct mm_struct*ipcbus_kcall_mm(const ipcbus_kcall*call){
	return call?call->mm:NULL;
}

void ipcbus_kcall_sender(const ipcbus_kcall*call,pid_t*pid,pid_t*tgid,pid_t*sid){
	if(pid)*pid=call->who.pid;
	if(tgid)*tgid=call->who.tgid;
	if(sid)*sid=call->who.sid;
}

uint8_t ipcbus_kcall_role(const ipcbus_kcall*call){
	return call?call->who.role:AUX_ROLE_NONE;
}

bool ipcbus_kcall_full_admin(const ipcbus_kcall*call,unsigned cap){
	return call&&ipcbus_sender_full_admin(&call->who,cap);
}

const char*ipcbus_kcall_role_unit(const ipcbus_kcall*call){
	return call&&call->who.role==AUX_ROLE_SERVICE?call->who.role_unit:NULL;
}

bool ipcbus_kcall_is_kernel(const ipcbus_kcall *call)
{
	return call && call->kernel_origin;
}

bool ipcbus_kcall_is_window_internal(const ipcbus_kcall *call)
{
	return call && call->kernel_origin && call->internal_trust == 1;
}

bool ipcbus_kcall_peer_in_unit(const ipcbus_kcall *call, const char *unit)
{
	return call && cgroup_matches_unit(call->who.cgroup, unit);
}

bool ipcbus_kcall_peer_display_component(const ipcbus_kcall*call,
	const char*unit,const char*display,const char*component){
	return call&&cgroup_matches_display_component(
		call->who.cgroup,unit,display,component
	);
}

bool ipcbus_kcall_peer_display_app(const ipcbus_kcall*call,
	const char*unit,const char*display){
	return call&&cgroup_matches_display_app(call->who.cgroup,unit,display);
}

// which of the call's descriptors a value of that type names, or -1
static int kcall_slot(const ipcbus_kcall*call,ipcbus_view v,ipcbus_type type){
	uint32_t index;
	if(!v.at||ipcbus_view_type(v)!=type)return -1;
	memcpy(&index,v.at+4,sizeof(index));
	return index<call->nfiles?(int)index:-1;
}

file*ipcbus_kcall_file(ipcbus_kcall*call,ipcbus_view v){
	int slot=kcall_slot(call,v,IPCBUS_TYPE_FD);
	return slot<0?NULL:file_ref(call->files[slot]);
}

int ipcbus_kcall_shm(ipcbus_kcall*call,ipcbus_view v,ipcbus_kshm*out){
	int slot=kcall_slot(call,v,IPCBUS_TYPE_SHM);
	uint64_t offset,size,start;
	uint32_t tag;
	file*backing;
	bool writable;
	int r;
	if(!out)return EINVAL;
	*out=(ipcbus_kshm){0};
	if(slot<0)return EINVAL;
	memcpy(&tag,v.at,sizeof(tag));
	memcpy(&offset,v.at+8,sizeof(offset));
	memcpy(&size,v.at+16,sizeof(size));
	writable=(tag>>8)&IPCBUS_VALUE_WRITE;
	if((r=ipcbus_shm_resolve(call->files[slot],offset,size,writable,&backing,&start)))return r;
	*out=(ipcbus_kshm){.file=file_ref(backing),.offset=start,.size=size,.writable=writable};
	return 0;
}

uint64_t ipcbus_kcall_bus(const ipcbus_kcall*call){
	return call->who.bus;
}

bool ipcbus_kcall_cancelled(const ipcbus_kcall*call){
	bool closed=call->caller&&__atomic_load_n(&call->caller->closed,__ATOMIC_ACQUIRE);
	return closed||signal_pending_fatal(task_current());
}

typedef struct kcall_wait{
	ipcbus_kcall*call;
	bool(*ready)(void*);
	void*priv;
}kcall_wait;

static bool kcall_wait_ready(void*priv){
	kcall_wait*w=priv;
	return ipcbus_kcall_cancelled(w->call)||w->ready(w->priv);
}

static void kcall_wait_gone(uint64_t bus,void*priv){
	(void)bus;
	wait_queue_wake_all(priv);
}

int ipcbus_kcall_wait(ipcbus_kcall*call,wait_queue*completion,bool(*ready)(void*),void*priv){
	ipcbus_kwatch*watch=NULL;
	kcall_wait w={.call=call,.ready=ready,.priv=priv};
	int r=0;
	if(!call||!completion||!ready)return EINVAL;
	if(call->caller&&(r=ipcbus_kcall_watch_bus(call,kcall_wait_gone,completion,&watch)))
		return r==ECONNRESET?ECANCELED:r;
	r=sched_handoff_wait_until(completion,kcall_wait_ready,&w);
	if(ipcbus_kcall_cancelled(call))r=ECANCELED;
	ipcbus_kwatch_cancel(watch);
	return r;
}

int ipcbus_kcall_watch_bus(ipcbus_kcall*call,void(*gone)(uint64_t bus,void*priv),void*priv,ipcbus_kwatch**out){
	ipcbus_conn*conn;
	ipcbus_kwatch*w;
	if(!out)return EINVAL;
	*out=NULL;
	if(!call||!gone||!(conn=call->caller))return EINVAL;
	if(!(w=malloc(sizeof(*w))))return ENOMEM;
	// one for whoever made it, one for the list
	*w=(ipcbus_kwatch){
		.refs=2,
		.conn=ipcbus_conn_get(conn),
		.gone=gone,
		.priv=priv,
		.idle=wait_queue_initiator("ipcbus-kwatch"),
	};
	spinlock_lock(&conn->lock);
	if(conn->closed){
		spinlock_unlock(&conn->lock);
		ipcbus_conn_put(conn);
		free(w);
		return ECONNRESET;
	}
	list_queue_push(&conn->watches,&w->node);
	w->listed=true;
	spinlock_unlock(&conn->lock);
	*out=w;
	return 0;
}

void ipcbus_kwatch_cancel(ipcbus_kwatch*w){
	ipcbus_conn*conn;
	bool listed;
	if(!w)return;
	conn=w->conn;
	spinlock_lock(&conn->lock);
	w->cancelled=true;
	if((listed=w->listed)){
		list_queue_remove(&conn->watches,&w->node);
		w->listed=false;
	}
	while(w->running&&w->running!=task_current())
		(void)wait_queue_wait_guarded_uninterruptible(&w->idle,&conn->lock);
	spinlock_unlock(&conn->lock);
	if(listed)ipcbus_kwatch_put(w);
	ipcbus_kwatch_put(w);
}

int ipcbus_kconn_create(size_t pool_size,ipcbus_kconn**out){
	int r=0;
	if(!out||pool_size>IPCBUS_POOL_MAX)return EINVAL;
	*out=ipcbus_conn_new((uint32_t)pool_size,true,&r);
	return *out?0:r;
}

void ipcbus_kconn_shutdown(ipcbus_kconn*conn){
	if(conn)ipcbus_conn_shutdown(conn);
}

int ipcbus_kconn_create_window(size_t pool_size, ipcbus_kconn **out)
{
	int r = ipcbus_kconn_create(pool_size, out);

	if (!r)
		(*out)->internal_trust = 1;
	return r;
}
uint64_t ipcbus_kconn_id(ipcbus_kconn*conn){return conn?conn->id:0;}

void ipcbus_kconn_destroy(ipcbus_kconn*conn){
	if(!conn)return;
	ipcbus_conn_shutdown(conn);
	ipcbus_conn_put(conn);
}

int ipcbus_kconn_subscribe(ipcbus_kconn*conn,const char*path,const char*name,uint64_t cookie,ipcbus_ksub**out){
	int r;
	if(!conn||!out)return EINVAL;
	*out=NULL;
	if((r=ipcbus_check_names(path,name)))return r;
	return ipcbus_sub_create(conn,NULL,IPCBUS_KIND_CHANNEL,path,name,cookie,out);
}

int ipcbus_kconn_watch(ipcbus_kconn*conn,const char*path,const char*name,uint64_t cookie,ipcbus_ksub**out){
	return ipcbus_kconn_subscribe_ex(conn,path,name,IPCBUS_REG_PROPERTY,cookie,out);
}

int ipcbus_kconn_subscribe_ex(ipcbus_kconn*conn,const char*path,const char*name,uint32_t flags,uint64_t cookie,ipcbus_ksub**out){
	uint8_t mode,kind;
	int r;
	if(!conn||!out)return EINVAL;
	*out=NULL;
	if((r=ipcbus_sub_flags(flags,&mode,&kind)))return r;
	if(mode!=IPCBUS_SUB_NAME){
		if((r=ipcbus_check_path(path)))return r;
		return ipcbus_sub_create_prefix(conn,NULL,mode,kind,path,cookie,out);
	}
	if((r=ipcbus_check_names(path,name)))return r;
	return ipcbus_sub_create(conn,NULL,kind,path,name,cookie,out);
}

void ipcbus_ksub_destroy(ipcbus_ksub*sub){
	ipcbus_sub_destroy(sub);
}

int ipcbus_kconn_recv(ipcbus_kconn*conn,const uint32_t*release,size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,int timeout_ms,size_t*count){
	if(!conn||!count||(nrelease&&!release)||(cap&&!ents))return EINVAL;
	return ipcbus_conn_recv(conn,release,nrelease,ents,cap,timeout_ms,0,count,NULL);
}

const struct ipcbus_msg_hdr*ipcbus_kconn_msg(ipcbus_kconn*conn,uint32_t off){
	if(!conn||off%IPCBUS_ALIGN||off>=conn->pool.size)return NULL;
	return (const struct ipcbus_msg_hdr*)(conn->pool.base+off);
}

const char*ipcbus_kconn_msg_name(const struct ipcbus_msg_hdr*hdr,const char**name){
	const char*path;
	if(name)*name=NULL;
	if(!hdr||!hdr->name_len)return NULL;
	path=(const char*)hdr+hdr->name_off;
	if(name)*name=path+strlen(path)+1;
	return path;
}

ipcbus_view ipcbus_kconn_value(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent){
	const struct ipcbus_msg_hdr*hdr=ent?ipcbus_kconn_msg(conn,ent->off):NULL;
	if(!hdr)return (ipcbus_view){0};
	return ipcbus_view_root((const uint8_t*)hdr+hdr->payload_off,hdr->payload_len,NULL);
}

// the file a received message's value of that type names, a reference of the caller's
static file*kconn_slot(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent,ipcbus_view v,ipcbus_type type){
	ipcbus_desc*d;
	uint32_t index;
	file*fo=NULL;
	if(!conn||!ent||!v.at||ipcbus_view_type(v)!=type)return NULL;
	memcpy(&index,v.at+4,sizeof(index));
	spinlock_lock(&conn->lock);
	if((d=ipcbus_pool_find_locked(&conn->pool,ent->handle))&&d->off==ent->off&&index<d->nfiles)
		fo=file_ref(d->files[index]);
	spinlock_unlock(&conn->lock);
	return fo;
}

file*ipcbus_kconn_file(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent,ipcbus_view v){
	return kconn_slot(conn,ent,v,IPCBUS_TYPE_FD);
}

int ipcbus_kconn_shm(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent,ipcbus_view v,ipcbus_kshm*out){
	file*window=kconn_slot(conn,ent,v,IPCBUS_TYPE_SHM);
	uint64_t offset,size,start;
	uint32_t tag;
	file*backing;
	bool writable;
	int r;
	if(!out){
		if(window)file_unref(window);
		return EINVAL;
	}
	*out=(ipcbus_kshm){0};
	if(!window)return EINVAL;
	memcpy(&tag,v.at,sizeof(tag));
	memcpy(&offset,v.at+8,sizeof(offset));
	memcpy(&size,v.at+16,sizeof(size));
	writable=(tag>>8)&IPCBUS_VALUE_WRITE;
	if(!(r=ipcbus_shm_resolve(window,offset,size,writable,&backing,&start)))
		*out=(ipcbus_kshm){.file=file_ref(backing),.offset=start,.size=size,.writable=writable};
	file_unref(window);
	return r;
}

int ipcbus_kconn_call(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms){
	return ipcbus_kconn_call_files(conn,path,name,data,len,NULL,0,reply,cap,reply_len,status,timeout_ms);
}

/* The answer's descriptors, as a client's table takes them. */
static int reply_handles(const void*value,size_t len,file*const*files,
	uint16_t nfiles,ipcbus_khandle*out,size_t cap,size_t*count){
	ipcbus_value_check_info info={.nfds=nfiles};
	size_t got=0;
	int r;
	*count=0;
	if((r=ipcbus_value_check(value,len,&info)))return r;
	for(uint16_t i=0;i<nfiles;i++){
		const uint8_t*at;
		uint64_t offset,size,start;
		file*backing;
		uint32_t tag;
		bool writable;
		if(got>=cap){r=EMSGSIZE;goto out;}
		if(!(info.shm&(UINT32_C(1)<<i))){
			out[got++]=(ipcbus_khandle){.file=file_ref(files[i])};
			continue;
		}
		at=(const uint8_t*)value+info.shm_at[i];
		memcpy(&tag,at,sizeof(tag));
		memcpy(&offset,at+8,sizeof(offset));
		memcpy(&size,at+16,sizeof(size));
		writable=(tag>>8)&IPCBUS_VALUE_WRITE;
		if((r=ipcbus_shm_resolve(files[i],offset,size,writable,&backing,&start)))
			goto out;
		out[got++]=(ipcbus_khandle){.file=file_ref(backing),.offset=start,.size=size,
			.writable=writable,.shared=true};
	}
	*count=got;
	return 0;
out:
	while(got)file_unref(out[--got].file);
	return r;
}

static int kcall_reply_handles(const ipcbus_kcall*kc,ipcbus_khandle*out,
	size_t cap,size_t*count){
	return reply_handles(kc->kreply,kc->reply_len,kc->reply_files,
		kc->reply_nfiles,out,cap,count);
}

static int kconn_call(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,file*const*files,size_t nfiles,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms,ipcbus_khandle*handles,size_t handle_cap,size_t*handle_count){
	ipcbus_value_check_info info={.nfds=(uint32_t)nfiles};
	ipcbus_msg msg={.data={.kptr=data,.len=len},.files=files,.nfiles=(uint16_t)nfiles};
	ipcbus_pending*p;
	ipcbus_method*m;
	int r;
	if((len&&!data)||(cap&&!reply)||!reply_len||!status||(nfiles&&!files)||nfiles>IPCBUS_MAX_FDS)return EINVAL;
	if(handles&&(!handle_cap||!handle_count))return EINVAL;
	if(handle_count)*handle_count=0;
	// the answer is checked where it lands
	if((uintptr_t)reply&7)return EINVAL;
	if(len>IPCBUS_PAYLOAD_MAX||cap>UINT32_MAX)return EMSGSIZE;
	*reply_len=0;
	*status=0;
	if((r=ipcbus_value_check(data,len,&info)))return r;
	if((r=ipcbus_check_names(path,name))||(r=ipcbus_call_lookup(path,name,NULL,&m)))return r;
	if(m->fn){
		// another kernel method takes the very files, as kernel code trusts kernel code
		ipcbus_kcall kc = {
			.kernel_origin = true,
			.internal_trust = conn ? conn->internal_trust : 0,
			.req = data,
			.req_len = len,
			.files = files,
			.nfiles = (uint16_t)nfiles,
			.kreply = reply,
			.cap = cap,
			// its answer stays in reply, but the method may watch the bus
			.caller = conn,
			.who = { .bus = conn ? conn->id : 0 },
		};
		int32_t result=0;
		r=ipcbus_kmethod_invoke(m,&kc,&result);
		ipcbus_method_put(m);
		*reply_len=kc.reply_len;
		*status=result;
		/* A staged answer nobody committed gives its files back. A
		 * committed kernel answer is this caller's: it takes its own
		 * references for the handles it wants, then drops the ones the
		 * answer carried. */
		if(kc.stage==IPCBUS_REPLY_STAGED)ipcbus_kcall_reply_discard(&kc);
		if(!r&&handles&&kc.reply_nfiles)
			r=kcall_reply_handles(&kc,handles,handle_cap,handle_count);
		if(kc.reply_nfiles){
			ipcbus_files_put(kc.reply_files,kc.reply_nfiles);
			kc.reply_nfiles=0;
		}
		if(!r&&kc.reply_len>cap)r=EMSGSIZE;
		return r;
	}
	p=ipcbus_pending_new(conn,m,false);
	ipcbus_method_put(m);
	if(!p)return ENOMEM;
	p->dst=IPCBUS_DST_KERNEL;
	p->kbuf=reply;
	p->reply_cap=(uint32_t)cap;
	if(!(r=ipcbus_call_start(p,&msg)))r=ipcbus_call_wait(p,timeout_ms);
	if(!r||r==EMSGSIZE){
		*reply_len=p->reply_len;
		*status=p->status;
	}
	if(!r&&!*status&&handles&&p->nfiles)
		r=reply_handles(reply,p->reply_len,p->files,p->nfiles,
			handles,handle_cap,handle_count);
	ipcbus_pending_put(p);
	return r;
}

int ipcbus_kconn_call_files(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,file*const*files,size_t nfiles,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms){
	return kconn_call(conn,path,name,data,len,files,nfiles,reply,cap,reply_len,status,
		timeout_ms,NULL,0,NULL);
}

int ipcbus_kconn_call_handles(ipcbus_kconn*conn,const char*path,const char*name,const void*data,size_t len,file*const*files,size_t nfiles,void*reply,size_t cap,size_t*reply_len,int*status,int timeout_ms,ipcbus_khandle*out,size_t out_cap,size_t*out_count){
	return kconn_call(conn,path,name,data,len,files,nfiles,reply,cap,reply_len,status,
		timeout_ms,out,out_cap,out_count);
}
