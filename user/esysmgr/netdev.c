/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Links made in software, by the kernel at /kernel/network
 *
 *   netdev:
 *     name: br0                             the link made (required)
 *     kind: dummy | veth | vlan | bridge | bond   (required)
 *     peer: veth1                           veth: the other end's name
 *     parent: eth0                          vlan: the interface it is on
 *     id: 10                                vlan: 1 to 4094
 *     mode: active-backup | round-robin     bond, active-backup unless said
 *     ports: [eth1, "eth*"]                 bridge, bond: its ports, in
 *                                           order, each up; a pattern is
 *                                           each that matches when it
 *                                           starts, but the link itself
 *     mtu: bytes
 *     mac: "aa:bb:cc:dd:ee:ff"
 *
 * Started, it makes the link, and is running; stopped, it takes it apart,
 * a veth's other end with it, and lets the ports go. It leaves the link
 * down: a network unit for it brings it up, with its addresses, and every
 * network unit starts after every netdev unit for that.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<net/if.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

#define KERNEL_NETWORK "/kernel/network"

typedef struct netdev{
	char*name;
	char*kind;
	char*peer;
	char*parent;
	long id;
	char*mode;
	char**ports;
	uint32_t mtu;
	bool has_mac;
	uint8_t mac[6];

	// made, so stopping takes it apart; kept while taking it apart fails, to be tried again
	bool made;
	// the ports it was given when it started, and of those the ones it brought up, to be let down again
	char**joined;
	char**raised;
}netdev;

#define NETDEV(u) ((netdev*)(u)->data)

static void netdev_free(unit*u){
	netdev*d=NETDEV(u);
	if(!d)return;
	free(d->name);
	free(d->kind);
	free(d->peer);
	free(d->parent);
	free(d->mode);
	strv_free(d->ports);
	strv_free(d->joined);
	strv_free(d->raised);
	free(d);
	u->data=NULL;
}

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static bool link_name_ok(const char*s){
	return s&&*s&&strlen(s)<IFNAMSIZ&&!strpbrk(s,"/ \t\n%");
}

// *to a copy of val, a link's name, no pattern
static int name_of(unit*u,const cfg*val,const char*key,char**to,char*error,size_t len){
	const char*s=cfg_str(val);
	if(!link_name_ok(s)||strchr(s,'*'))FAIL("%s: %s is an interface's name",u->name,key);
	if(!(*to=strdup(s)))return ENOMEM;
	return 0;
}

static int netdev_parse(unit*u,const cfg*c,char*error,size_t len){
	static const char*const kinds[]={"dummy","veth","vlan","bridge","bond",NULL};
	netdev*d;
	long v;
	int r;
	bool known=false,ports,veth,vlan;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a netdev needs a netdev: map",u->name);
	if(!(d=calloc(1,sizeof(*d))))return ENOMEM;
	u->data=d;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*val=c->items[i];
		if(!strcmp(key,"name")){
			if((r=name_of(u,val,key,&d->name,error,len)))return r;
		}else if(!strcmp(key,"kind")){
			const char*s=cfg_str(val);
			for(size_t k=0;s&&kinds[k];k++)if(!strcmp(s,kinds[k]))known=true;
			if(!known)FAIL("%s: kind is dummy, veth, vlan, bridge or bond",u->name);
			if(!(d->kind=strdup(s)))return ENOMEM;
		}else if(!strcmp(key,"peer")){
			if((r=name_of(u,val,key,&d->peer,error,len)))return r;
		}else if(!strcmp(key,"parent")){
			if((r=name_of(u,val,key,&d->parent,error,len)))return r;
		}else if(!strcmp(key,"id")){
			if(!cfg_long(val,&d->id)||d->id<1||d->id>4094)FAIL("%s: id is 1 to 4094",u->name);
		}else if(!strcmp(key,"mode")){
			const char*s=cfg_str(val);
			if(!s||(strcmp(s,"active-backup")&&strcmp(s,"round-robin")))FAIL("%s: mode is active-backup or round-robin",u->name);
			if(!(d->mode=strdup(s)))return ENOMEM;
		}else if(!strcmp(key,"ports")){
			if(!(d->ports=cfg_strings(val)))FAIL("%s: ports is a list of interfaces",u->name);
			for(size_t k=0;d->ports[k];k++)if(!link_name_ok(d->ports[k]))
				FAIL("%s: port %s is no interface's name, nor a pattern of one",u->name,d->ports[k]);
		}else if(!strcmp(key,"mtu")){
			if(!cfg_long(val,&v)||v<68||v>65535)FAIL("%s: mtu is 68 to 65535",u->name);
			d->mtu=(uint32_t)v;
		}else if(!strcmp(key,"mac")){
			if(!cfg_str(val)||!net_parse_mac(cfg_str(val),d->mac))FAIL("%s: mac is six bytes as aa:bb:cc:dd:ee:ff",u->name);
			d->has_mac=true;
		}else FAIL("%s: a netdev has no %s",u->name,key);
	}
	if(!d->name)FAIL("%s: a netdev needs a name",u->name);
	if(!d->kind)FAIL("%s: a netdev needs a kind",u->name);
	ports=!strcmp(d->kind,"bridge")||!strcmp(d->kind,"bond");
	veth=!strcmp(d->kind,"veth");
	vlan=!strcmp(d->kind,"vlan");
	if(veth!=(d->peer!=NULL))FAIL("%s: peer is a veth's, which needs one",u->name);
	if(d->peer&&!strcmp(d->peer,d->name))FAIL("%s: a veth's ends have names of their own",u->name);
	if(vlan!=(d->parent!=NULL)||vlan!=(d->id!=0))FAIL("%s: parent and id are a vlan's, which needs both",u->name);
	if(d->mode&&strcmp(d->kind,"bond"))FAIL("%s: mode is a bond's",u->name);
	if(d->ports&&!ports)FAIL("%s: ports are a bridge's or a bond's",u->name);
	return 0;
}

static int link_create(const netdev*d){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	ipcbus_value_set(args,"kind",ipcbus_value_string(d->kind));
	ipcbus_value_set(args,"name",ipcbus_value_string(d->name));
	if(d->peer)ipcbus_value_set(args,"peer",ipcbus_value_string(d->peer));
	if(d->parent){
		ipcbus_value_set(args,"parent",ipcbus_value_string(d->parent));
		ipcbus_value_set(args,"id",ipcbus_value_int(d->id));
	}
	if(d->mode)ipcbus_value_set(args,"mode",ipcbus_value_string(d->mode));
	r=bus_kernel_call_with(KERNEL_NETWORK,"LinkCreate",args);
	ipcbus_value_free(args);
	return r;
}

// port given to master and up, *raised when it was down until now
static int port_join(const char*port,const char*master,bool*raised){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	*raised=false;
	ipcbus_value_set(args,"name",ipcbus_value_string(port));
	ipcbus_value_set(args,"master",ipcbus_value_string(master));
	r=bus_kernel_call_with(KERNEL_NETWORK,"LinkMaster",args);
	ipcbus_value_free(args);
	if(r)return r;
	*raised=!net_link_is_up(port);
	return net_link_up(port);
}

// each port it says, in the order it says them, given to the link; 0 or an errno with the reason set
static int join_ports(unit*u){
	netdev*d=NETDEV(u);
	struct if_nameindex*names;
	int r=0;
	if(!d->ports)return 0;
	if(!(names=if_nameindex())){
		unit_set_reason(u,"cannot list interfaces: %s",strerror(errno));
		return errno;
	}
	for(size_t k=0;d->ports[k]&&!r;k++){
		bool pattern=strchr(d->ports[k],'*')!=NULL,found=false;
		for(struct if_nameindex*i=names;i->if_index&&!r;i++){
			bool raised;
			if(!strcmp(i->if_name,d->name)||strv_has(d->joined,i->if_name))continue;
			if(pattern?!net_matches(d->ports[k],i->if_name):strcmp(d->ports[k],i->if_name))continue;
			found=true;
			if((r=port_join(i->if_name,d->name,&raised))){
				/*
				 * One a pattern happened to match that cannot be a port, as
				 * one already another's, a link of its own, or no Ethernet:
				 * passed over, the rest still taken. One named is what was
				 * asked for, and failing it fails the unit.
				 */
				if(pattern&&(r==EBUSY||r==ELOOP||r==EPROTONOSUPPORT||r==EINVAL)){
					mgr_log(LOG_WARN,"%s: %s, which %s matches, cannot be a port of it: %s",u->name,i->if_name,d->ports[k],strerror(r));
					r=0;
					continue;
				}
				unit_set_reason(u,"%s: cannot be a port of it: %s",i->if_name,strerror(r));
			}else if(!(d->joined=strv_add(d->joined,i->if_name)))r=ENOMEM;
			else if(raised&&!(d->raised=strv_add(d->raised,i->if_name)))r=ENOMEM;
		}
		if(!r&&!found&&!pattern){
			unit_set_reason(u,"there is no interface %s for a port",d->ports[k]);
			r=ENODEV;
		}
	}
	if_freenameindex(names);
	return r;
}

static void take_apart(unit*u){
	netdev*d=NETDEV(u);
	int r;
	if(d->made){
		if((r=bus_kernel_call(KERNEL_NETWORK,"LinkDelete","name",d->name))&&r!=ENOENT)
			mgr_log(LOG_WARN,"%s: cannot take %s apart: %s",u->name,d->name,strerror(r));
		// still there: tried again when it next starts, rather than taken for gone
		else d->made=false;
	}
	// the ports, let go with it, down again as they were before it took them
	for(size_t i=0;d->raised&&d->raised[i];i++)if((r=net_link_down(d->raised[i]))&&r!=ENODEV&&r!=ENXIO)
		mgr_log(LOG_WARN,"%s: cannot take %s down again: %s",u->name,d->raised[i],strerror(r));
	strv_free(d->joined);
	d->joined=NULL;
	strv_free(d->raised);
	d->raised=NULL;
}

static int netdev_start(unit*u){
	netdev*d=NETDEV(u);
	int r;
	// left from a stop that could not take it apart: that first
	if(d->made){
		take_apart(u);
		if(d->made){
			unit_set_reason(u,"%s, made before, cannot be taken apart to be made again",d->name);
			return EBUSY;
		}
	}
	if((r=link_create(d))){
		if(r==EEXIST)unit_set_reason(u,"there is an interface %s already",d->name);
		else unit_set_reason(u,"cannot make %s: %s",d->name,strerror(r));
		return r;
	}
	d->made=true;
	if(!(d->joined=calloc(1,sizeof(char*))))r=ENOMEM;
	else if((r=net_link_set(d->name,d->mtu,d->has_mac?d->mac:NULL)))
		unit_set_reason(u,"cannot set its MTU or MAC: %s",strerror(r));
	else r=join_ports(u);
	if(r){
		take_apart(u);
		return r;
	}
	unit_set_active(u,STAT_RUNNING);
	return 0;
}

static void netdev_stop(unit*u){
	take_apart(u);
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

static void netdev_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	netdev*d=NETDEV(u);
	ipcbus_write_key(w,"interface");
	ipcbus_write_string(w,d->name);
	ipcbus_write_key(w,"kind");
	ipcbus_write_string(w,d->kind);
	if(d->ports){
		ipcbus_write_key(w,"ports");
		ipcbus_write_array_begin(w);
		for(size_t i=0;d->joined&&d->joined[i];i++)ipcbus_write_string(w,d->joined[i]);
		ipcbus_write_array_end(w);
	}
}

size_t netdev_makes(unit*u,const char*out[2]){
	netdev*d=u->type==UNIT_NETDEV?NETDEV(u):NULL;
	size_t n=0;
	// one that could not be read has none
	if(!d||!d->name)return 0;
	out[n++]=d->name;
	if(d->peer)out[n++]=d->peer;
	return n;
}

int netdev_uses(unit*u,const char*link){
	netdev*d=u->type==UNIT_NETDEV?NETDEV(u):NULL;
	int how=0;
	if(!d)return 0;
	if(d->parent&&!strcmp(d->parent,link))return 2;
	for(size_t i=0;d->ports&&d->ports[i];i++){
		if(!strchr(d->ports[i],'*')){
			if(!strcmp(d->ports[i],link))return 2;
		}else if(net_matches(d->ports[i],link))how=1;
	}
	return how;
}

const unit_ops netdev_ops={
	.parse=netdev_parse,
	.start=netdev_start,
	.stop=netdev_stop,
	.describe=netdev_describe,
	.free=netdev_free,
};
