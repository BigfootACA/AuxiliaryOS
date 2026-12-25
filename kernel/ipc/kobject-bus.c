/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include"kobject-bus-private.h"

typedef struct bus_property{
	kobject_bus*bus;
	const kobject_bus_property*desc;
	ipcbus_kproperty*prop;
	bool pending;
}bus_property;

typedef struct bus_method{
	kobject_bus*bus;
	const kobject_bus_method*desc;
	ipcbus_kmethod*method;
}bus_method;

struct kobject_bus{
	const kobject_bus_desc*desc;
	void*data;
	bus_property*props;
	bus_method*methods;
	ipcbus_kchannel*changed;
	spinlock lock;
	unsigned active;
	bool stopping;
	delayed_work notifications;
	unsigned fail_changed;
	unsigned fail_set_id;
	bool fail_set;
};

static int update_properties(kobject_bus*bus,unsigned id);

static bool enter(kobject_bus*bus){
	spinlock_lock(&bus->lock);
	bool live=!bus->stopping;
	if(live)__atomic_add_fetch(&bus->active,1,__ATOMIC_RELAXED);
	spinlock_unlock(&bus->lock);
	return live;
}

static void leave(kobject_bus*bus){
	__atomic_sub_fetch(&bus->active,1,__ATOMIC_RELEASE);
}

int kobject_bus_reply(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	return r?r:ipcbus_kcall_reply(call,data,len);
}

int kobject_bus_path(char*out,size_t size,const char*prefix,const char*id){
	static const char hex[]="0123456789abcdef";
	size_t n=strlen(prefix);
	if(n+2>size)return ENAMETOOLONG;
	memcpy(out,prefix,n);
	out[n++]='/';
	for(const unsigned char*p=(const unsigned char*)id;*p;p++){
		bool plain=(*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='-';
		if(n+(plain?1:3)>=size)return ENAMETOOLONG;
		if(plain)out[n++]=*p;
		else{out[n++]='_';out[n++]=hex[*p>>4];out[n++]=hex[*p&15];}
	}
	out[n]=0;
	return *id?0:EINVAL;
}

static int read_property(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	bus_property*p=data;
	if(!enter(p->bus))return ENODEV;
	int r=p->desc->get_cred?p->desc->get_cred(w,read,p->bus->data,p->desc->id):
		p->desc->get(w,p->bus->data,p->desc->id);
	const void*value;
	size_t len;
	if(!r)r=ipcbus_writer_finish(w,&value,&len);
	if(!r&&ipcbus_view_type(ipcbus_view_root(value,len,NULL))!=p->desc->type)r=EINVAL;
	leave(p->bus);
	return r;
}

static int review_property(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*data){
	bus_property*p=data;
	(void)prop;(void)sender;
	if(!enter(p->bus))return -ENODEV;
	int r=ipcbus_view_type(value)==p->desc->type?0:EINVAL;
	if(!r)r=p->desc->set(p->bus->data,p->desc->id,value);
	if(!r)r=update_properties(p->bus,p->desc->id);
	leave(p->bus);
	return r?-r:1;
}

static int call_method(ipcbus_kcall*call,void*data){
	bus_method*m=data;
	if(!enter(m->bus))return -ENODEV;
	ipcbus_kread read;
	ipcbus_kcall_read(call,&read);
	gid_t gid=m->desc->gid?:m->desc->group;
	bool group=read.gid==gid;
	for(size_t i=0;!group&&i<read.ngroups;i++)group=read.groups[i]==gid;
	bool allowed=!read.uid||(m->desc->mode&0001)||
		(gid&&group&&(m->desc->mode&0010));
	int r=allowed?m->desc->call(call,m->bus->data):-EACCES;
	leave(m->bus);
	return r;
}

void kobject_bus_unregister(kobject_bus*bus){
	if(!bus)return;
	spinlock_lock(&bus->lock);
	bus->stopping=true;
	spinlock_unlock(&bus->lock);
	while(__atomic_load_n(&bus->active,__ATOMIC_ACQUIRE))task_yield();
	cancel_delayed_work_sync(&bus->notifications);
	for(size_t i=0;i<bus->desc->nmethods;i++)ipcbus_kmethod_destroy(bus->methods[i].method);
	for(size_t i=0;i<bus->desc->nproperties;i++)ipcbus_kproperty_destroy(bus->props[i].prop);
	ipcbus_kchannel_destroy(bus->changed);
	free(bus->methods);
	free(bus->props);
	free(bus);
}

static void notify_property(bus_property*p){
	kobject_bus*bus=p->bus;
	spinlock_lock(&bus->lock);
	bool pending=p->pending&&!bus->stopping;
	unsigned fail=bus->fail_changed;
	p->pending=false;
	spinlock_unlock(&bus->lock);
	if(!pending)return;
	if(!ipcbus_kchannel_listening(bus->changed))return;
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	int r=fail==1?ENOMEM:ipcbus_write_string(&w,p->desc->name);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=fail==2?ENOMEM:ipcbus_kchannel_send(bus->changed,data,len);
	ipcbus_writer_fini(&w);
	if(r){
		spinlock_lock(&bus->lock);
		p->pending=true;
		if(!bus->stopping)queue_delayed_work(system_wq,&bus->notifications,100);
		spinlock_unlock(&bus->lock);
	}
}

static void retry_notifications(work_struct*work){
	kobject_bus*bus=container_of(to_delayed_work(work),kobject_bus,notifications);
	for(size_t i=0;i<bus->desc->nproperties;i++)notify_property(&bus->props[i]);
}

void kobject_bus_test_fail_changed(kobject_bus*bus,unsigned stage){
	spinlock_lock(&bus->lock);
	bus->fail_changed=stage;
	spinlock_unlock(&bus->lock);
}

void kobject_bus_flush_changed(kobject_bus*bus){
	flush_delayed_work(&bus->notifications);
}

void kobject_bus_test_fail_set(kobject_bus*bus,unsigned id,bool fail){
	bus->fail_set_id=id;
	bus->fail_set=fail;
}

int kobject_bus_register(const char*path,const kobject_bus_desc*desc,void*data,kobject_bus**out){
	int r=ENOMEM;
	if(!out||!desc)return EINVAL;
	*out=NULL;
	kobject_bus*bus=zalloc(sizeof(*bus));
	if(!bus)return ENOMEM;
	bus->desc=desc;
	bus->data=data;
	spinlock_init(&bus->lock);
	INIT_DELAYED_WORK(&bus->notifications,retry_notifications);
	bus->props=zalloc(sizeof(*bus->props)*(desc->nproperties?:1));
	bus->methods=zalloc(sizeof(*bus->methods)*(desc->nmethods?:1));
	if(!bus->props||!bus->methods){
		free(bus->props);free(bus->methods);free(bus);
		return ENOMEM;
	}
	uint32_t access=desc->system_only?IPCBUS_SYSTEM_ONLY:0;
	r=ipcbus_kchannel_create_mode(path,"Changed",access|(desc->changed_mode?:0444),&bus->changed);
	for(size_t i=0;i<desc->nproperties&&!r;i++){
		bus_property*p=&bus->props[i];
		const void*value;
		size_t len;
		uint32_t mode=desc->properties[i].mode?:desc->properties[i].set?0644:0444;
		mode|=access;
		ipcbus_writer w;
		*p=(bus_property){.bus=bus,.desc=&desc->properties[i]};
		ipcbus_writer_init(&w,NULL,0);
		if(p->desc->lazy)r=ipcbus_kproperty_create_lazy(path,p->desc->name,
			p->desc->set?IPCBUS_PROP_REVIEW:IPCBUS_PROP_READONLY,
			mode,p->desc->set?review_property:NULL,read_property,p,&p->prop);
		else{
			r=read_property(&w,NULL,p);
			if(!r)r=ipcbus_writer_finish(&w,&value,&len);
			if(!r)r=ipcbus_kproperty_create_mode(path,p->desc->name,
				p->desc->set?IPCBUS_PROP_REVIEW:IPCBUS_PROP_READONLY,
				mode,
				value,len,p->desc->set?review_property:NULL,p,&p->prop);
		}
		if(!r&&p->desc->get_cred)ipcbus_kproperty_set_per_caller(p->prop,true);
		if(!r)r=ipcbus_kproperty_set_perm(p->prop,0,p->desc->gid,
			mode&~IPCBUS_ROLE_FLAGS,NULL,0);
		if(!r&&!p->desc->lazy)r=ipcbus_kproperty_set_reader(p->prop,read_property,p);
		ipcbus_writer_fini(&w);
	}
	for(size_t i=0;i<desc->nmethods&&!r;i++){
		bus_method*m=&bus->methods[i];
		*m=(bus_method){.bus=bus,.desc=&desc->methods[i]};
		r=ipcbus_kmethod_create_group(path,m->desc->name,m->desc->flags,
			m->desc->gid?:m->desc->group,m->desc->mode?:0600,
			call_method,m,&m->method);
	}
	if(r)kobject_bus_unregister(bus);
	else *out=bus;
	return r;
}

int kobject_bus_set(kobject_bus*bus,unsigned id,ipcbus_writer*w){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	if(r)return r;
	for(size_t i=0;i<bus->desc->nproperties;i++)if(bus->props[i].desc->id==id){
		bus_property*p=&bus->props[i];
		if(ipcbus_view_type(ipcbus_view_root(data,len,NULL))!=p->desc->type)return EINVAL;
		if(p->desc->suppress_same&&ipcbus_kproperty_same(p->prop,data,len))return 0;
		r=bus->fail_set&&bus->fail_set_id==id?ENOMEM:ipcbus_kproperty_set(p->prop,data,len);
		if(!r){
			spinlock_lock(&bus->lock);
			p->pending=true;
			spinlock_unlock(&bus->lock);
			notify_property(p);
		}
		return r;
	}
	return ENOENT;
}

static int update_properties(kobject_bus*bus,unsigned id){
	int result=ENOENT;
	for(size_t i=0;i<bus->desc->nproperties;i++)if(bus->props[i].desc->id==id){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		int r=ipcbus_kproperty_read(bus->props[i].prop,&w);
		if(!r)r=kobject_bus_set(bus,id,&w);
		ipcbus_writer_fini(&w);
		result=r;
		break;
	}
	return result;
}

int kobject_bus_update(kobject_bus*bus,unsigned id){
	if(!bus||!enter(bus))return ENODEV;
	int result=update_properties(bus,id);
	leave(bus);
	return result;
}

int kobject_bus_read(kobject_bus*bus,unsigned id,const ipcbus_kread*read,ipcbus_writer*w){
	if(!bus||!w)return EINVAL;
	for(size_t i=0;i<bus->desc->nproperties;i++)if(bus->props[i].desc->id==id){
		bus_property*p=&bus->props[i];
		if(!enter(bus))return ENODEV;
		int r=p->desc->get_cred?p->desc->get_cred(w,read,bus->data,id):p->desc->get(w,bus->data,id);
		leave(bus);
		return r;
	}
	return ENOENT;
}

bool kobject_bus_listening(kobject_bus*bus,unsigned id){
	for(size_t i=0;bus&&i<bus->desc->nproperties;i++)
		if(bus->props[i].desc->id==id)return ipcbus_kproperty_listening(bus->props[i].prop);
	return false;
}

bool kobject_bus_maybe_listening(kobject_bus*bus,unsigned id){
	for(size_t i=0;bus&&i<bus->desc->nproperties;i++)
		if(bus->props[i].desc->id==id)return ipcbus_kproperty_maybe_listening(bus->props[i].prop);
	return false;
}

#ifdef CONFIG_SELFTEST
void kobject_bus_test_locked(kobject_bus*bus,unsigned id,void(*fn)(void)){
	for(size_t i=0;bus&&i<bus->desc->nproperties;i++)
		if(bus->props[i].desc->id==id)ipcbus_test_kproperty_locked(bus->props[i].prop,fn);
}
#endif
