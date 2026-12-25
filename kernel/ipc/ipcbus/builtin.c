/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The bus's introspection methods under /bus:
 *
 *   Ping   answers with what it was sent, descriptors and all: the bus is
 *          there, and a kernel method to measure the cost of a call against
 *   Stats  under /kernel/ipcbus, how many names, buses, calls,
 *          subscriptions, descriptors in
 *          flight, shared memory windows, properties and property values
 *          exist, a MAP of INTEGERs; a stress run checks they all come
 *          back once its processes exit
 *   List   the channels, methods and properties there are, under
 *          {"prefix": STRING} if asked, "/" otherwise: an ARRAY of MAPs
 *          {"path", "name", "kind": IPCBUS_OBJ_*, "pid" and "bus" of their
 *          maker, 0 for the kernel, their owning "uid" and "gid", "mode"
 *          and, if they have one, "acl", an ARRAY of {"tag", "perm", "id"
 *          of a named user or group} as <linux/posix_acl.h> numbers them,
 *          and "description" if they have one}, in no particular order;
 *          the status is how many
 *   Properties
 *          every property right at {"path": STRING} the caller may read, a
 *          MAP of their names and values, which never shows part of a
 *          write of several; the status is how many
 *   Policy under /kernel/ipcbus, who may make names where, see policy.c.
 *          From root,
 *          {"prefix": STRING, "uid": INTEGER, "gid": INTEGER} gives a
 *          prefix to a user, and a group's members if gid is there, and
 *          {"prefix": STRING, "remove": true} takes it back. The answer is
 *          every rule, an ARRAY of {"prefix", "uid", "gid"}; the status is
 *          how many
 */
#define TAG "ipcbus"
#include<kernel/ns/capable.h>
#include"ipcbus-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

#define BUS_PATH "/bus"
#define KERNEL_PATH "/kernel/ipcbus"

static int ping(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	int r;
	(void)priv;
	// what came with it goes back as new descriptors of the caller's
	if((r=ipcbus_kcall_reply_files(call,request.at,ipcbus_view_size(request),call->files,call->nfiles)))return -r;
	return 0;
}

void ipcbus_stats_get(ipcbus_stats*stats){
	stats->entries=(uint32_t)ipcbus_entry_count();
	stats->conns=__atomic_load_n(&ipcbus_alive_conns,__ATOMIC_RELAXED);
	stats->calls=__atomic_load_n(&ipcbus_alive_calls,__ATOMIC_RELAXED);
	stats->subs=__atomic_load_n(&ipcbus_alive_subs,__ATOMIC_RELAXED);
	stats->files=(uint32_t)ipcbus_files_inflight();
	stats->windows=__atomic_load_n(&ipcbus_alive_windows,__ATOMIC_RELAXED);
	stats->properties=__atomic_load_n(&ipcbus_alive_properties,__ATOMIC_RELAXED);
	stats->values=__atomic_load_n(&ipcbus_alive_values,__ATOMIC_RELAXED);
}

static int stats(ipcbus_kcall*call,void*priv){
	uint64_t buf[IPCBUS_REPLY_INLINE/8];
	ipcbus_writer w;
	ipcbus_stats s;
	const void*data;
	size_t len;
	int r;
	(void)priv;
	ipcbus_stats_get(&s);
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entries");
	ipcbus_write_int(&w,s.entries);
	ipcbus_write_key(&w,"conns");
	ipcbus_write_int(&w,s.conns);
	ipcbus_write_key(&w,"calls");
	ipcbus_write_int(&w,s.calls);
	ipcbus_write_key(&w,"subs");
	ipcbus_write_int(&w,s.subs);
	ipcbus_write_key(&w,"files");
	ipcbus_write_int(&w,s.files);
	ipcbus_write_key(&w,"windows");
	ipcbus_write_int(&w,s.windows);
	ipcbus_write_key(&w,"properties");
	ipcbus_write_int(&w,s.properties);
	ipcbus_write_key(&w,"values");
	ipcbus_write_int(&w,s.values);
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&len))||(r=ipcbus_kcall_reply(call,data,len)))return -r;
	return 0;
}

/*
 * The object of e for List, e->lock held: false when there is none, only
 * subscribers. Its permissions come with their list referenced.
 */
static bool listed_locked(ipcbus_entry*e,ipcbus_sender*owner,ipcbus_perm*perm,ipcbus_pvalue**desc){
	const ipcbus_perm*p=ipcbus_entry_perm_locked(e);
	if(e->ch){
		*owner=e->ch->owner;
		*desc=ipcbus_pvalue_get(e->ch->desc);
	}else if(e->m){
		*owner=e->m->owner;
		*desc=ipcbus_pvalue_get(e->m->desc);
	}else if(e->prop){
		*owner=e->prop->owner;
		*desc=ipcbus_pvalue_get(e->prop->desc);
	}else return false;
	*perm=*p;
	ipcbus_kpublication_get(perm->publication);
	perm_acl_get(perm->acl);
	devfs_acl_get(perm->device_acl);
	return true;
}

// an access control list as an ARRAY of {"tag", "perm"} and "id" for named entries
static void write_acl(ipcbus_writer*w,const perm_acl*acl,uint32_t mode){
	ipcbus_write_array_begin(w);
	for(uint32_t i=0;i<acl->count;i++){
		struct posix_acl_xattr_entry e=acl->ent[i];
		// the mode says what the owner, mask and other entries are
		if(e.e_tag==ACL_USER_OBJ)e.e_perm=(uint16_t)((mode>>6)&7);
		else if(e.e_tag==ACL_MASK)e.e_perm=(uint16_t)((mode>>3)&7);
		else if(e.e_tag==ACL_OTHER)e.e_perm=(uint16_t)(mode&7);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"tag");
		ipcbus_write_int(w,e.e_tag);
		ipcbus_write_key(w,"perm");
		ipcbus_write_int(w,e.e_perm);
		if(e.e_tag==ACL_USER||e.e_tag==ACL_GROUP){
			ipcbus_write_key(w,"id");
			ipcbus_write_int(w,e.e_id);
		}
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
}

// a description larger than this is left out of a list, which holds every object's
#define LISTED_DESC_MAX 4096U

static void write_listed(ipcbus_writer*w,const ipcbus_entry*e,const ipcbus_sender*owner,const ipcbus_perm*perm,const ipcbus_pvalue*desc,bool readable,unsigned nested,int error,bool ready){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");
	ipcbus_write_string(w,e->key);
	ipcbus_write_key(w,"name");
	ipcbus_write_string(w,e->name);
	ipcbus_write_key(w,"kind");
	ipcbus_write_int(w,e->kind);
	ipcbus_write_key(w,"pid");
	ipcbus_write_int(w,owner->pid);
	ipcbus_write_key(w,"uid");
	ipcbus_write_int(w,perm->uid);
	ipcbus_write_key(w,"gid");
	ipcbus_write_int(w,perm->gid);
	ipcbus_write_key(w,"mode");
	ipcbus_write_int(w,perm->mode);
	// who else may, and what it says it is, for those who may read it
	if(perm->acl&&readable){
		ipcbus_write_key(w,"acl");
		write_acl(w,perm->acl,perm->mode);
	}
	ipcbus_write_key(w,"bus");
	ipcbus_write_int(w,(int64_t)owner->bus);
	if(error&&readable){
		ipcbus_write_key(w,"unavailable");ipcbus_write_bool(w,true);
		ipcbus_write_key(w,"error");ipcbus_write_int(w,error);
		ipcbus_write_key(w,"stage");ipcbus_write_string(w,e->kind==IPCBUS_KIND_PROPERTY?"getter":"call");
	}
	if(!ready&&readable){ipcbus_write_key(w,"valueReady");ipcbus_write_bool(w,false);}
	if(desc&&readable){
		ipcbus_view v=ipcbus_view_root(desc->data,desc->len,NULL);
		ipcbus_write_key(w,"description");
		/*
		 * One object's says what it is, it does not make the list fail for
		 * everyone: too large or too deep to go here, it is left out.
		 */
		if(desc->len>LISTED_DESC_MAX||w->depth+nested+ipcbus_view_depth(v)>IPCBUS_VALUE_DEPTH)ipcbus_write_null(w);
		else ipcbus_write_view(w,v);
	}
	ipcbus_write_map_end(w);
}

bool ipcbus_listed_write(ipcbus_writer*w,ipcbus_entry*entry,ipcbus_kcall*call,unsigned nested){
	ipcbus_pvalue*desc=NULL;
	ipcbus_sender owner;
	ipcbus_perm perm;
	ipcbus_kread read;
	ipcbus_kcall_read(call,&read);
	if(!ipcbus_entry_visible(entry,&read))return false;
	spinlock_lock(&entry->lock);
	const ipcbus_perm*access=ipcbus_entry_perm_locked(entry);
	bool live=(!access||!access->publication||
		ipcbus_perm_allows_locked(access,call->cred,PERM_READ))&&
		ipcbus_perm_listed_locked(access,read.bus,call->cred)&&
		listed_locked(entry,&owner,&perm,&desc);
	bool prop_cap_ok=!entry->prop||ipcbus_property_allows(entry->prop,call->cred,PERM_READ);
	int error=entry->prop?__atomic_load_n(&entry->prop->read_error,__ATOMIC_ACQUIRE):
		entry->m?__atomic_load_n(&entry->m->last_error,__ATOMIC_ACQUIRE):0;
	bool ready=!entry->prop||entry->prop->value_ready;
	spinlock_unlock(&entry->lock);
	if(live){
		bool readable=entry->kind==IPCBUS_KIND_METHOD||
			(prop_cap_ok&&ipcbus_perm_allows(entry,&perm,call->cred,PERM_READ));
		write_listed(w,entry,&owner,&perm,desc,readable,nested,error,ready);
		ipcbus_perm_fini(&perm);
	}
	ipcbus_pvalue_put(desc);
	return live;
}

static int list_names(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_entry**found=NULL;
	const char*prefix="/";
	size_t cap=0,n,total,len;
	const void*data;
	ipcbus_writer w;
	ipcbus_kread read;
	int r,count=0;
	(void)priv;
	if(request.at&&!ipcbus_view_is_null(request)){
		ipcbus_view at=ipcbus_view_get(request,"prefix");
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
		if(at.at&&!(prefix=ipcbus_view_string(at,NULL)))return -EINVAL;
	}
	if(ipcbus_check_path(prefix))return -EINVAL;
	if((r=ipcbus_namespace_prepare(prefix)))return -r;
	ipcbus_kcall_read(call,&read);
	/*
	 * As many as there are, once there is room for them all, and no more
	 * than a list has: more than that may come only on a later look, with
	 * room enough, and is not a list cut short either.
	 */
	while((n=ipcbus_entry_collect_visible(prefix,true,found,cap,&total,&read,call->cred)),total>cap||total>IPCBUS_LIST_MAX){
		while(n)ipcbus_entry_put(found[--n]);
		free(found);
		if(total>IPCBUS_LIST_MAX)return -E2BIG;
		cap=total+16;
		if(!(found=malloc(cap*sizeof(*found))))return -ENOMEM;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<n;i++){
		ipcbus_entry*e=found[i];
		if(ipcbus_listed_write(&w,e,call,0))count++;
		ipcbus_entry_put(e);
	}
	free(found);
	ipcbus_write_array_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:count;
}

static int properties(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_kread read;
	const char*path=NULL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r,count=0;
	(void)priv;
	if(ipcbus_view_type(request)==IPCBUS_TYPE_MAP)path=ipcbus_view_string(ipcbus_view_get(request,"path"),NULL);
	if(!path||ipcbus_check_path(path))return -EINVAL;
	if((r=ipcbus_namespace_prepare(path)))return -r;
	ipcbus_kcall_read(call,&read);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(!(r=ipcbus_property_read_path(path,call->cred,&read,&w,&count))){
		ipcbus_write_map_end(&w);
		if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	}
	ipcbus_writer_fini(&w);
	return r?-r:count;
}

static int policy(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*prefix=NULL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=0,n;
	(void)priv;
	if(ipcbus_view_type(request)==IPCBUS_TYPE_MAP)prefix=ipcbus_view_string(ipcbus_view_get(request,"prefix"),NULL);
	if(prefix){
		bool remove=false;
		int64_t uid=-1,gid=-1;
		if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
			return -EPERM;
		(void)ipcbus_view_bool(ipcbus_view_get(request,"remove"),&remove);
		if(remove)r=ipcbus_policy_remove(prefix);
		else if(!ipcbus_view_int(ipcbus_view_get(request,"uid"),&uid)||uid<0||uid>UINT32_MAX)r=EINVAL;
		else{
			(void)ipcbus_view_int(ipcbus_view_get(request,"gid"),&gid);
			r=ipcbus_policy_set(prefix,(uint32_t)uid,gid);
		}
		if(r)return -r;
		/*
		 * Policy updates are common while loading service units. Their reply
		 * must stay small as the table grows; only a no-argument query lists
		 * every rule.
		 */
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_null(&w);
		if((r=ipcbus_writer_finish(&w,&data,&len))){
			ipcbus_writer_fini(&w);
			return -r;
		}
		r=ipcbus_kcall_reply(call,data,len);
		ipcbus_writer_fini(&w);
		return r?-r:0;
	}
	ipcbus_writer_init(&w,NULL,0);
	if((n=ipcbus_policy_write(&w))>=0&&!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	if(n<0)return n;
	return r?-r:n;
}

static void ipcbus_builtin_init(void){
	ipcbus_kmethod*m;
	int r;
	ipcbus_pending_cache_init();
	r=ipcbus_kmethod_create_group(BUS_PATH,"Ping",0,0,0555,ping,NULL,&m);
	if(r)
		log_error("register " BUS_PATH " Ping failed: %s",strerror(r));
	r=ipcbus_kmethod_create_group(KERNEL_PATH,"Stats",0,0,0555,stats,NULL,&m);
	if(r)
		log_error("register " KERNEL_PATH " Stats failed: %s",strerror(r));
	r=ipcbus_kmethod_create_group(BUS_PATH,"List",0,0,0555,list_names,NULL,&m);
	if(r)
		log_error("register " BUS_PATH " List failed: %s",strerror(r));
	r=ipcbus_kmethod_create_group(BUS_PATH,"Properties",0,0,0555,properties,NULL,&m);
	if(r)
		log_error("register " BUS_PATH " Properties failed: %s",strerror(r));
	r=ipcbus_kmethod_create_group(KERNEL_PATH,"Policy",0,0,0555,policy,NULL,&m);
	if(r)
		log_error("register " KERNEL_PATH " Policy failed: %s",strerror(r));
}

REGISTER_TASK_INIT(ipcbus_builtin_init);
