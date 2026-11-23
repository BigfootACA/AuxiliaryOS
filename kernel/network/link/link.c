/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Links made in software
 *
 * On IPCBUS at /kernel/network, CAP_NET_ADMIN changes links:
 *
 *   LinkCreate {kind, name, ...}   dummy: nothing more; veth: peer, the
 *                                  other end's name; vlan: parent, the
 *                                  interface it is tagged on, and id,
 *                                  1-4094; bridge: nothing more; bond:
 *                                  mode, active-backup, the default, or
 *                                  round-robin; a random MAC each but a
 *                                  vlan, which has its parent's; made down
 *   LinkDelete {name}              one made so, a veth's other end, and
 *                                  the vlans made on either; a bridge's or
 *                                  a bond's ports are let go
 *   LinkMaster {name, master}      any Ethernet interface made a port of
 *                                  a bridge or a bond; without master, a
 *                                  port no more
 *   LinkList                       [{name, kind, peer, parent, id, ports,
 *                                  mode, active}] each made so
 *   LinkFdb {name}                 [{address, port, age-ms}] a bridge has
 *                                  heard
 *
 * There is no netlink: this is how they are made, and ioctls set them up
 * as any other interface once they are there.
 */
#define TAG "link"
#include<stdio.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/ns/capable.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include"link-private.h"

#define LINK_BUS_PATH "/kernel/network"
// links made at most, against anyone filling the kernel with them
#define LINKS_MAX 256

static const char*const kind_names[LINK_KINDS]={
	[LINK_DUMMY]="dummy",[LINK_VETH]="veth",[LINK_VLAN]="vlan",[LINK_BRIDGE]="bridge",[LINK_BOND]="bond",
};

spinlock link_peer_lock=spinlock_initiator;

// what was made here, held, under links_lock, which making and taking apart sleep under
typedef struct made{
	struct made*next;
	net_device*dev;
}made;

static mutex links_lock=mutex_initiator("links");
static made*links;
static size_t nlinks;

void link_random_address(uint8_t address[ETH_ALEN]){
	ethernet_random_address(address);
}

bool link_nest_enter(void){
	task*t=task_current();
	if(!t)return true;
	if(t->net_nesting>=LINK_NEST_MAX)return false;
	t->net_nesting++;
	return true;
}

void link_nest_leave(void){
	task*t=task_current();
	if(t&&t->net_nesting)t->net_nesting--;
}

net_device*link_alloc(link_kind kind,const char*name,const net_device_ops*ops,size_t extra){
	uint8_t address[ETH_ALEN];
	net_device*dev=netdev_alloc(sizeof(link_priv)+extra,name,ops);
	if(!dev)return NULL;
	link_of(dev)->kind=kind;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=ETH_DATA_LEN;
	/*
	 * No queue: what it is sent it hands on there and then, within the
	 * sending, so a loop of links is a depth link_nest_enter() stops,
	 * not a queue that refills itself for ever. It is kept so.
	 */
	dev->tx_queue_len=0;
	dev->no_queue=true;
	link_random_address(address);
	if(netdev_set_address(dev,address,sizeof(address))){
		netdev_put(dev);
		errno=EINVAL;
		return NULL;
	}
	return dev;
}

// registered and noted as made here, holding dev's reference; 0 or an errno
static int keep_locked(net_device*dev){
	made*m=zalloc(sizeof(*m));
	int r;
	if(!m)return ENOMEM;
	if((r=netdev_register(dev))){
		free(m);
		return r;
	}
	m->dev=dev;
	m->next=links;
	links=m;
	nlinks++;
	return 0;
}

/*
 * Unregistered and let go of, the caller having taken it off links: 0, or
 * why it is registered still, kept whole and held for the caller to put
 * back on links, so a later LinkDelete tries again rather than leave one
 * registered that nothing made here knows of.
 */
static int drop(net_device*dev){
	int r;
	// a stop that fails leaves it registered, which is tried again
	for(int tries=0;(r=netdev_unregister(dev))&&tries<8;tries++)task_yield();
	if(r){
		log_warn("%s: cannot be taken apart: %s",dev->name,strerror(r));
		return r;
	}
	if(link_of(dev)->kind==LINK_BRIDGE)link_bridge_fini(dev);
	netdev_put(dev);
	return 0;
}

// a vlan made here on lower, its name in name; false when there is none
static bool vlan_on_locked(net_device*lower,char name[NETDEV_NAME_LEN]){
	for(made*m=links;m;m=m->next){
		net_device*on;
		if(link_of(m->dev)->kind!=LINK_VLAN||!(on=link_vlan_lower(m->dev)))continue;
		netdev_put(on);
		if(on==lower){
			memcpy(name,m->dev->name,NETDEV_NAME_LEN);
			return true;
		}
	}
	return false;
}

static int unlink_locked(const char*name){
	made**at,*m;
	net_device*peer,*back=NULL;
	char upper[NETDEV_NAME_LEN];
	int r;
	for(at=&links;*at&&strcmp((*at)->dev->name,name);at=&(*at)->next);
	if(!(m=*at))return ENOENT;
	// the vlans on it go first, and the list with them
	if(vlan_on_locked(m->dev,upper)){
		do (void)unlink_locked(upper);
		while(vlan_on_locked(m->dev,upper));
		for(at=&links;*at!=m;at=&(*at)->next);
	}
	*at=m->next;
	nlinks--;
	spinlock_lock(&link_peer_lock);
	peer=link_of(m->dev)->peer;
	link_of(m->dev)->peer=NULL;
	if(peer){
		back=link_of(peer)->peer;
		link_of(peer)->peer=NULL;
	}
	spinlock_unlock(&link_peer_lock);
	// the other end's hold on this one
	if(back)netdev_put(back);
	// nothing more comes in for it from below
	if(link_of(m->dev)->kind==LINK_VLAN)link_vlan_detach(m->dev);
	// nor from its ports, nor does it hold on to them
	if(link_is_master(m->dev))link_ports_release(m->dev);
	// still registered: on links again, cut off from all it was joined to, to be deleted again
	if((r=drop(m->dev))){
		m->next=links;
		links=m;
		nlinks++;
	}else free(m);
	// a veth's other end goes with it, and the reference each end held of the other
	if(peer){
		char other[NETDEV_NAME_LEN];
		memcpy(other,peer->name,sizeof(other));
		netdev_put(peer);
		(void)unlink_locked(other);
	}
	return r;
}

// 0 for a name a new link may have, EINVAL for none a link could, EEXIST for one taken
static int name_check(const char*name){
	net_device*dev;
	// nor a pattern registration would fill in, as dummy%d: the link would be another name than asked for, never found again
	if(!name||!*name||strlen(name)>=NETDEV_NAME_LEN||strpbrk(name,"/ %"))return EINVAL;
	if((dev=netdev_get_by_name(name))){
		netdev_put(dev);
		return EEXIST;
	}
	return 0;
}

/*
 * Whether dev is registered still, looked at after a link was hung on it:
 * its going away clears this before it tells anyone, so one hung on it
 * before is taken off by what it tells, and one hung on it after sees it
 * gone here, and takes itself off.
 */
static bool still_there(net_device*dev){
	return __atomic_load_n(&dev->registered,__ATOMIC_ACQUIRE);
}

static int create(ipcbus_view request){
	const char*kind=ipcbus_view_string(ipcbus_view_get(request,"kind"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	const char*peer_name=ipcbus_view_string(ipcbus_view_get(request,"peer"),NULL);
	net_device*dev=NULL,*peer=NULL;
	int r=0;
	if(!kind||!name)return EINVAL;
	if((r=name_check(name)))return r;
	if(nlinks>=LINKS_MAX)return ENOSPC;
	if(!strcmp(kind,kind_names[LINK_DUMMY])||!strcmp(kind,kind_names[LINK_BRIDGE])){
		bool bridge=!strcmp(kind,kind_names[LINK_BRIDGE]);
		dev=bridge?link_alloc(LINK_BRIDGE,name,&link_bridge_ops,link_bridge_size):
			link_alloc(LINK_DUMMY,name,&link_dummy_ops,0);
		if(!dev)return errno?:ENOMEM;
		if((r=keep_locked(dev)))netdev_put(dev);
		return r;
	}
	if(!strcmp(kind,kind_names[LINK_BOND])){
		link_bond_mode mode;
		if(link_bond_mode_parse(ipcbus_view_string(ipcbus_view_get(request,"mode"),NULL),&mode))return EINVAL;
		if(!(dev=link_alloc(LINK_BOND,name,&link_bond_ops,link_bond_size)))return errno?:ENOMEM;
		link_bond_init(dev,mode);
		if((r=keep_locked(dev)))netdev_put(dev);
		return r;
	}
	if(!strcmp(kind,kind_names[LINK_VLAN])){
		const char*parent=ipcbus_view_string(ipcbus_view_get(request,"parent"),NULL);
		net_device*lower;
		int64_t id=0;
		if(!parent||!ipcbus_view_int(ipcbus_view_get(request,"id"),&id)||id<1||id>4094)return EINVAL;
		if(!(lower=netdev_get_by_name(parent)))return ENODEV;
		if(!(dev=link_alloc(LINK_VLAN,name,&link_vlan_ops,0)))r=errno?:ENOMEM;
		else if(!(r=link_vlan_attach(dev,lower,(uint16_t)id))){
			// the one below gone while it was hung on it: nothing to tag onto
			if(!still_there(lower))r=ENODEV;
			else r=keep_locked(dev);
			if(r)link_vlan_detach(dev);
		}
		if(r&&dev)netdev_put(dev);
		netdev_put(lower);
		return r;
	}
	if(strcmp(kind,kind_names[LINK_VETH]))return EPROTONOSUPPORT;
	if(!peer_name||!strcmp(peer_name,name))return EINVAL;
	// two links made at once, both counted
	if(nlinks+2>LINKS_MAX)return ENOSPC;
	if((r=name_check(peer_name)))return r;
	if(!(dev=link_alloc(LINK_VETH,name,&link_veth_ops,0))||!(peer=link_alloc(LINK_VETH,peer_name,&link_veth_ops,0))){
		if(dev)netdev_put(dev);
		return ENOMEM;
	}
	// each end holds the other, let go of when they are taken apart
	link_of(dev)->peer=netdev_get(peer);
	link_of(peer)->peer=netdev_get(dev);
	if((r=keep_locked(dev))){
		netdev_put(link_of(dev)->peer);
		netdev_put(link_of(peer)->peer);
		netdev_put(dev);
		netdev_put(peer);
		return r;
	}
	if((r=keep_locked(peer))){
		// the one end made goes, and with it its hold on the other
		link_of(peer)->peer=NULL;
		netdev_put(dev);
		(void)unlink_locked(name);
		netdev_put(peer);
		return r;
	}
	return 0;
}

static made*find_link_locked(const char*name){
	for(made*m=links;m;m=m->next)if(!strcmp(m->dev->name,name))return m;
	return NULL;
}

int netdev_vlan_create(net_device*lower,const char*name,uint16_t vid,uint8_t priority){
	net_device*dev=NULL;
	int r;
	if(!lower||!name||!vid||vid>4094||priority>7)return EINVAL;
	if((r=mutex_lock(&links_lock)))return r;
	if((r=name_check(name)))goto out;
	if(nlinks>=LINKS_MAX){
		r=ENOSPC;
		goto out;
	}
	if(!(dev=link_alloc(LINK_VLAN,name,&link_vlan_ops,0))){
		r=errno?:ENOMEM;
		goto out;
	}
	if((r=link_vlan_attach(dev,lower,vid)))goto release;
	link_vlan_set_priority(dev,priority);
	if(!still_there(lower))r=ENODEV;
	else r=keep_locked(dev);
	if(r){
		link_vlan_detach(dev);
	}else goto out;
release:
	netdev_put(dev);
out:
	mutex_unlock(&links_lock);
	return r;
}

int netdev_vlan_remove(const char*name){
	made*m;
	int r;
	if(!name)return EINVAL;
	if((r=mutex_lock(&links_lock)))return r;
	if(!(m=find_link_locked(name))||link_of(m->dev)->kind!=LINK_VLAN)r=ENOENT;
	else r=unlink_locked(name);
	mutex_unlock(&links_lock);
	return r;
}

int netdev_vlan_set_priority_for(net_device*lower,uint16_t vid,uint8_t priority){
	made*m;
	int r;
	if(!lower||!vid||vid>4094||priority>7)return EINVAL;
	if((r=mutex_lock(&links_lock)))return r;
	r=ENOENT;
	for(m=links;m;m=m->next){
		if(link_of(m->dev)->kind!=LINK_VLAN||link_of(m->dev)->lower!=lower||
			link_of(m->dev)->vid!=vid)continue;
		link_vlan_set_priority(m->dev,priority);
		r=0;
		break;
	}
	mutex_unlock(&links_lock);
	return r;
}

int netdev_vlan_set_priority(const char*name,uint8_t priority){
	made*m;
	int r;
	if(!name||priority>7)return EINVAL;
	if((r=mutex_lock(&links_lock)))return r;
	if(!(m=find_link_locked(name))||link_of(m->dev)->kind!=LINK_VLAN)r=ENOENT;
	else{
		link_vlan_set_priority(m->dev,priority);
		r=0;
	}
	mutex_unlock(&links_lock);
	return r;
}

uint16_t netdev_vlan_id(net_device*dev){
	if(!dev||dev->ops!=&link_vlan_ops)return 0;
	return link_of(dev)->vid;
}

static ipcbus_view request_map(ipcbus_kcall*call){
	ipcbus_view request=ipcbus_kcall_request(call);
	return ipcbus_view_type(request)==IPCBUS_TYPE_MAP?request:(ipcbus_view){0};
}

static int create_call(ipcbus_kcall*call,void*priv){
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if((r=mutex_lock(&links_lock)))return -r;
	r=create(request_map(call));
	mutex_unlock(&links_lock);
	return -r;
}

static int delete_call(ipcbus_kcall*call,void*priv){
	const char*name=ipcbus_view_string(ipcbus_view_get(request_map(call),"name"),NULL);
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if(!name)return -EINVAL;
	if((r=mutex_lock(&links_lock)))return -r;
	r=unlink_locked(name);
	mutex_unlock(&links_lock);
	return -r;
}

static made*find_locked(const char*name){
	made*m=links;
	while(m&&strcmp(m->dev->name,name))m=m->next;
	return m;
}

// {name, master}: name made a port of master, a bridge made here; {name}: a port no more
static int master_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=request_map(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	const char*master=ipcbus_view_string(ipcbus_view_get(request,"master"),NULL);
	net_device*dev;
	made*m;
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if(!name)return -EINVAL;
	if((r=mutex_lock(&links_lock)))return -r;
	// looked up under the lock, so a link taken apart meanwhile is not found
	if(!(dev=netdev_get_by_name(name))){
		mutex_unlock(&links_lock);
		return -ENODEV;
	}
	if(!master||!*master)r=link_port_remove(dev);
	else if(!(m=find_locked(master)))r=ENODEV;
	else if(!link_is_master(m->dev))r=EINVAL;
	// made a port of one going away, as a card pulled out: it is not one
	else if(!(r=link_port_add(m->dev,dev))&&!still_there(dev)){
		(void)link_port_remove(dev);
		r=ENODEV;
	}
	mutex_unlock(&links_lock);
	netdev_put(dev);
	return -r;
}

// {name}: what a bridge has heard where
static int fdb_call(ipcbus_kcall*call,void*priv){
	const char*name=ipcbus_view_string(ipcbus_view_get(request_map(call),"name"),NULL);
	ipcbus_writer w;
	const void*data;
	size_t len;
	made*m;
	int r;
	(void)priv;
	if(!name)return -EINVAL;
	if((r=mutex_lock(&links_lock)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	if(!(m=find_locked(name)))r=ENODEV;
	else if(link_of(m->dev)->kind!=LINK_BRIDGE)r=EINVAL;
	else r=link_bridge_fdb(m->dev,&w);
	mutex_unlock(&links_lock);
	if(!r&&!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return -r;
}

static int list_call(ipcbus_kcall*call,void*priv){
	ipcbus_writer w;
	const void*data;
	size_t len,n=0;
	int r;
	(void)priv;
	if((r=mutex_lock(&links_lock)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(made*m=links;m;m=m->next,n++){
		link_priv*p=link_of(m->dev);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"name");
		ipcbus_write_string(&w,m->dev->name);
		ipcbus_write_key(&w,"kind");
		ipcbus_write_string(&w,kind_names[p->kind]);
		spinlock_lock(&link_peer_lock);
		if(p->peer){
			char peer[NETDEV_NAME_LEN];
			memcpy(peer,p->peer->name,sizeof(peer));
			spinlock_unlock(&link_peer_lock);
			ipcbus_write_key(&w,"peer");
			ipcbus_write_string(&w,peer);
		}else spinlock_unlock(&link_peer_lock);
		if(p->kind==LINK_VLAN){
			net_device*lower=link_vlan_lower(m->dev);
			if(lower){
				ipcbus_write_key(&w,"parent");
				ipcbus_write_string(&w,lower->name);
				netdev_put(lower);
			}
			ipcbus_write_key(&w,"id");
			ipcbus_write_int(&w,p->vid);
		}
		if(link_is_master(m->dev)){
			net_device*ports[LINK_PORTS_MAX];
			size_t nports=link_ports(m->dev,ports,LINK_PORTS_MAX);
			ipcbus_write_key(&w,"ports");
			ipcbus_write_array_begin(&w);
			for(size_t i=0;i<nports;i++){
				ipcbus_write_string(&w,ports[i]->name);
				netdev_put(ports[i]);
			}
			ipcbus_write_array_end(&w);
		}
		if(p->kind==LINK_BOND){
			char active[NETDEV_NAME_LEN];
			ipcbus_write_key(&w,"mode");
			ipcbus_write_string(&w,link_bond_mode_name(m->dev));
			if(link_bond_active(m->dev,active)){
				ipcbus_write_key(&w,"active");
				ipcbus_write_string(&w,active);
			}
		}
		ipcbus_write_map_end(&w);
	}
	mutex_unlock(&links_lock);
	ipcbus_write_array_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:(int)n;
}

static void link_bus_init(void){
	static const struct{
		const char*name;
		ipcbus_kmethod_fn fn;
		bool root;
	}methods[]={
		{"LinkCreate",create_call,true},
		{"LinkDelete",delete_call,true},
		{"LinkMaster",master_call,true},
		{"LinkList",list_call,false},
		{"LinkFdb",fdb_call,false},
	};
	for(size_t i=0;i<sizeof(methods)/sizeof(*methods);i++){
		ipcbus_kmethod*m;
		int r;
		r=ipcbus_kmethod_create_group(LINK_BUS_PATH,methods[i].name,0,methods[i].root?IPCBUS_GROUP_NETADMIN:0,
			IPCBUS_SYSTEM_ONLY|(methods[i].root?0750:0555),methods[i].fn,NULL,&m);
		if(r)
			log_error("register %s %s failed: %s",LINK_BUS_PATH,methods[i].name,strerror(r));
	}
}
REGISTER_TASK_INIT(link_bus_init);
