// SPDX-License-Identifier: GPL-2.0-only
#include<net/if.h>
#include<netinet/in.h>
#include<kernel/core/sections.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include"../ipcbus/network-bus.h"
#include"wireguard.h"

#define WG_PATH NET_BUS_PATH "/wireguard"

struct wg_owner{
	struct wg_owner*next;
	net_device*dev;
	ipcbus_kwatch*watch;
	uint64_t bus;
	char name[NETDEV_NAME_LEN];
};

static mutex control_lock=mutex_initiator("wireguard-control");
static struct wg_owner*owners;
static bool prepared;

static bool read_name(ipcbus_view args,const char*field,char name[NETDEV_NAME_LEN]){
	size_t length;
	const char*s=net_bus_arg_string(args,field,&length);
	if(!s||!length||length>=NETDEV_NAME_LEN||strlen(s)!=length||
	   !strcmp(s,".")||!strcmp(s,".."))return false;
	for(size_t i=0;i<length;i++)
		if(!((s[i]>='a'&&s[i]<='z')||(s[i]>='A'&&s[i]<='Z')||
		   (s[i]>='0'&&s[i]<='9')||s[i]=='_'||s[i]=='-'||s[i]=='.'))return false;
	memcpy(name,s,length+1);
	return true;
}

static bool read_ip(ipcbus_view args,const char*field,uint32_t*address,bool loopback){
	size_t length;
	const char*s=net_bus_arg_string(args,field,&length);
	uint32_t host;
	if(!s||length>15||strlen(s)!=length||net_bus_parse_ipv4(s,address))return false;
	host=ntohl(*address);
	return (host>>24)!=0&&host<0xe0000000U&&(loopback||(host>>24)!=127);
}

static int read_config(ipcbus_kcall*call,ipcbus_view args,struct wg_config*cfg){
	file*f;
	size_t size;
	int64_t port;
	const void*key;
	int r=0;
	if(!read_name(args,"name",cfg->name)||!read_name(args,"underlay",cfg->underlay)||
	   !read_ip(args,"address",&cfg->address,false)||
	   !read_ip(args,"allowed_ip",&cfg->allowed_ip,false)||
	   !read_ip(args,"endpoint",&cfg->endpoint,true)||cfg->address==cfg->allowed_ip||
	   cfg->address==cfg->endpoint||cfg->allowed_ip==cfg->endpoint||
	   !net_bus_arg_int(args,"listen_port",1,65535,&port))return EINVAL;
	cfg->listen_port=port;
	if(!net_bus_arg_int(args,"endpoint_port",1,65535,&port))return EINVAL;
	cfg->endpoint_port=port;
	key=ipcbus_view_blob(ipcbus_view_get(args,"peer_key"),&size);
	if(!key||size!=sizeof(cfg->peer))return EINVAL;
	memcpy(cfg->peer,key,size);
	f=ipcbus_kcall_file(call,ipcbus_view_get(args,"private_key"));
	if(!f)return EINVAL;
	if(!shmem_file_is(f)||(r=file_get_size(f,&size))||size!=sizeof(cfg->secret))
		r=EINVAL;
	else r=file_pread(f,0,cfg->secret,sizeof(cfg->secret));
	file_unref(f);
	return r;
}

static struct wg_owner**find_owner(const char*name){
	struct wg_owner**at=&owners;
	while(*at&&strcmp((*at)->name,name))at=&(*at)->next;
	return at;
}

static void owner_gone(uint64_t bus,void*data){
	struct wg_owner*entry=data,**at;
	bool removed=false;
	(void)bus;
	mutex_lock_uninterruptible(&control_lock);
	for(at=&owners;*at&&*at!=entry;at=&(*at)->next);
	if(*at){
		/* The manager owns unregister, including on caller exit. */
		wg_destroy(entry->dev);
		*at=entry->next;
		removed=true;
	}
	mutex_unlock(&control_lock);
	if(removed){
		ipcbus_kwatch_cancel(entry->watch);
		free(entry);
	}
}

static int start_call(ipcbus_kcall*call,void*priv){
	struct wg_config cfg={0};
	struct wg_owner*entry=NULL;
	ipcbus_view args=ipcbus_kcall_request(call);
	unsigned count=0;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if((r=read_config(call,args,&cfg)))goto out;
	if(!(entry=zalloc(sizeof(*entry)))){r=ENOMEM;goto out;}
	entry->bus=ipcbus_kcall_bus(call);
	strlcpy(entry->name,cfg.name,sizeof(entry->name));
	mutex_lock_uninterruptible(&control_lock);
	/* Check the same /32 cannot select two tunnels or be a local address. */
	for(struct wg_owner*it=owners;it;it=it->next){
		struct wg_device*w=it->dev->private;
		if(!strcmp(it->name,cfg.name)){r=EEXIST;goto unlock;}
		if(w->address==cfg.address||w->allowed_ip==cfg.allowed_ip||
		   w->address==cfg.allowed_ip||w->allowed_ip==cfg.address){
			r=EADDRINUSE;goto unlock;
		}
		count++;
	}
	if(count>=WG_MAX_DEVICES){r=ENOSPC;goto unlock;}
	if((r=wg_create(&cfg,&entry->dev)))goto unlock;
	if((r=ipcbus_kcall_watch_bus(call,owner_gone,entry,&entry->watch))){
		wg_destroy(entry->dev);
		goto unlock;
	}
	entry->next=owners;
	owners=entry;
	entry=NULL;
unlock:
	mutex_unlock(&control_lock);
out:
	explicit_bzero(cfg.secret,sizeof(cfg.secret));
	free(entry);
	return net_bus_status(r);
}

static int stop_call(ipcbus_kcall*call,void*priv){
	struct wg_owner**at,*entry;
	char name[NETDEV_NAME_LEN];
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!read_name(ipcbus_kcall_request(call),"name",name))return -EINVAL;
	mutex_lock_uninterruptible(&control_lock);
	at=find_owner(name);
	entry=*at;
	if(!entry)r=ENOENT;
	else if(entry->bus!=ipcbus_kcall_bus(call))r=EACCES;
	else if(!(r=wg_destroy(entry->dev)))*at=entry->next;
	mutex_unlock(&control_lock);
	if(!r){
		ipcbus_kwatch_cancel(entry->watch);
		free(entry);
	}
	return net_bus_status(r);
}

static int status_call(ipcbus_kcall*call,void*priv){
	struct wg_owner*entry;
	char name[NETDEV_NAME_LEN];
	net_device_info info;
	struct wg_device*w;
	ipcbus_writer reply;
	const void*data;
	size_t length;
	bool established=false;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!read_name(ipcbus_kcall_request(call),"name",name))return -EINVAL;
	mutex_lock_uninterruptible(&control_lock);
	entry=*find_owner(name);
	if(!entry)r=ENOENT;
	else if(entry->bus!=ipcbus_kcall_bus(call))r=EACCES;
	else{
		w=entry->dev->private;
		r=netdev_get_info(entry->dev,&info);
		established=__atomic_load_n(&w->established,__ATOMIC_ACQUIRE);
	}
	mutex_unlock(&control_lock);
	if(r)return net_bus_status(r);
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"name");ipcbus_write_string(&reply,name);
	ipcbus_write_key(&reply,"ifindex");ipcbus_write_int(&reply,info.ifindex);
	ipcbus_write_key(&reply,"up");ipcbus_write_bool(&reply,(info.flags&NETDEV_F_UP)!=0);
	ipcbus_write_key(&reply,"established");ipcbus_write_bool(&reply,established);
	ipcbus_write_map_end(&reply);
	if(!(r=ipcbus_writer_finish(&reply,&data,&length)))r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&reply);
	return net_bus_status(r);
}

static int wg_bus_init(void){
	ipcbus_kmethod *start=NULL,*stop=NULL,*status=NULL;
	int r=0;
	mutex_lock_uninterruptible(&control_lock);
	if(prepared)goto out;
	if((r=ipcbus_kmethod_create_group(WG_PATH,"Start",IPCBUS_REG_SECRET,0,0500,start_call,NULL,&start))||
	   (r=ipcbus_kmethod_create_group(WG_PATH,"Stop",0,0,0500,stop_call,NULL,&stop))||
	   (r=ipcbus_kmethod_create_group(WG_PATH,"Status",0,0,0500,status_call,NULL,&status))){
		ipcbus_kmethod_destroy(status);
		ipcbus_kmethod_destroy(stop);
		ipcbus_kmethod_destroy(start);
	}else prepared=true;
out:
	mutex_unlock(&control_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(wireguard,WG_PATH,wg_bus_init);
