/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * bridge: its ports made one segment. A source address heard on a port is
 * remembered there for five minutes from when it was last heard; a frame
 * for an address remembered goes out on that port alone, any other on
 * every port but the one it came in on. What is for the bridge's own
 * address, or for everyone, comes in on the bridge as well, which sends as
 * one more station on the segment. Frames for the link-local group
 * 01:80:c2:00:00:0x, which bridges do not pass on, stop at it.
 */
#define TAG "link"
#include<kernel/time/timer.h>
#include"link-private.h"
#include<stdio.h>

#define FDB_BUCKETS 256
// addresses remembered at most, against a flood of made-up ones
#define FDB_MAX 4096
#define FDB_AGE_MS (300*1000)

typedef struct fdb_entry{
	struct fdb_entry*next;
	uint8_t address[ETH_ALEN];
	uint32_t ifindex;
	uint64_t seen;
}fdb_entry;

typedef struct bridge{
	spinlock lock;
	// taken apart: nothing more is remembered
	bool dead;
	size_t count;
	fdb_entry*bucket[FDB_BUCKETS];
}bridge;

const size_t link_bridge_size=sizeof(bridge);

static bridge*bridge_of(net_device*dev){
	return (bridge*)link_of(dev)->own;
}

static size_t bucket_of(const uint8_t address[ETH_ALEN]){
	uint32_t h=2166136261u;
	for(size_t i=0;i<ETH_ALEN;i++)h=(h^address[i])*16777619u;
	return h%FDB_BUCKETS;
}

static bool stale(const fdb_entry*e,uint64_t now){
	return now-e->seen>=FDB_AGE_MS;
}

// a bucket's stale entries taken out onto gone, under the lock
static void prune_locked(bridge*b,fdb_entry**head,uint64_t now,fdb_entry**gone){
	fdb_entry*e;
	for(fdb_entry**at=head;(e=*at);){
		if(!stale(e,now)){
			at=&e->next;
			continue;
		}
		*at=e->next;
		e->next=*gone;
		*gone=e;
		b->count--;
	}
}

static void entries_free(fdb_entry*gone){
	fdb_entry*e;
	while((e=gone)){
		gone=e->next;
		free(e);
	}
}

// address heard on the port of ifindex
static void learn(bridge*b,const uint8_t address[ETH_ALEN],uint32_t ifindex){
	fdb_entry**head=&b->bucket[bucket_of(address)],*e,*fresh=NULL,*gone=NULL;
	uint64_t now=timer_read_milliseconds();
	for(int pass=0;pass<2;pass++){
		spinlock_lock(&b->lock);
		for(e=*head;e&&memcmp(e->address,address,ETH_ALEN);e=e->next);
		if(e){
			e->ifindex=ifindex;
			e->seen=now;
		}else if(fresh&&!b->dead){
			prune_locked(b,head,now,&gone);
			if(b->count<FDB_MAX){
				fresh->next=*head;
				*head=fresh;
				b->count++;
				fresh=NULL;
			}
		}
		spinlock_unlock(&b->lock);
		// not there yet: one to put there, made with no lock held
		if(e||pass||b->dead||!(fresh=zalloc(sizeof(*fresh))))break;
		memcpy(fresh->address,address,ETH_ALEN);
		fresh->ifindex=ifindex;
		fresh->seen=now;
	}
	free(fresh);
	entries_free(gone);
}

// the ifindex of the port address was last heard on, 0 for none
static uint32_t where(bridge*b,const uint8_t address[ETH_ALEN]){
	uint64_t now=timer_read_milliseconds();
	uint32_t ifindex=0;
	spinlock_lock(&b->lock);
	for(fdb_entry*e=b->bucket[bucket_of(address)];e;e=e->next)
		if(!memcmp(e->address,address,ETH_ALEN)&&!stale(e,now))ifindex=e->ifindex;
	spinlock_unlock(&b->lock);
	return ifindex;
}

// what was heard on ifindex, or everything when it is 0, forgotten; dead: and nothing more
static void forget(bridge*b,uint32_t ifindex,bool dead){
	fdb_entry*gone=NULL,*e;
	spinlock_lock(&b->lock);
	if(dead)b->dead=true;
	for(size_t i=0;i<FDB_BUCKETS;i++)for(fdb_entry**at=&b->bucket[i];(e=*at);){
		if(ifindex&&e->ifindex!=ifindex){
			at=&e->next;
			continue;
		}
		*at=e->next;
		e->next=gone;
		gone=e;
		b->count--;
	}
	spinlock_unlock(&b->lock);
	entries_free(gone);
}

void link_bridge_port_gone(net_device*master,net_device*port){
	forget(bridge_of(master),port->ifindex,false);
}

void link_bridge_fini(net_device*dev){
	forget(bridge_of(dev),0,true);
}

// the frame out on the port of ifindex, or on every one but from when it is 0
static void forward(net_device*master,net_device*from,uint32_t ifindex,const void*frame,size_t length){
	net_device*out[LINK_PORTS_MAX];
	size_t n;
	if(!link_nest_enter()){
		netdev_account_rx_error(master);
		return;
	}
	n=link_ports(master,out,LINK_PORTS_MAX);
	/*
	 * Where it was learnt to be no port any more, as one that went while a
	 * frame from it was being learnt: flooded, as one not learnt is,
	 * rather than sent nowhere until the entry ages out.
	 */
	if(ifindex){
		bool there=false;
		for(size_t i=0;i<n&&!there;i++)there=out[i]->ifindex==ifindex;
		if(!there)ifindex=0;
	}
	for(size_t i=0;i<n;i++){
		if(out[i]!=from&&(!ifindex||out[i]->ifindex==ifindex))(void)netdev_queue_xmit(out[i],frame,length);
		netdev_put(out[i]);
	}
	link_nest_leave();
}

static bool link_local(const uint8_t address[ETH_ALEN]){
	static const uint8_t group[5]={0x01,0x80,0xc2,0x00,0x00};
	return !memcmp(address,group,sizeof(group))&&!(address[5]&0xf0);
}

int link_bridge_receive(
	net_device*master,net_device*port,const void*frame,size_t length,
	const net_packet_info*info
){
	const ethernet_header*h=frame;
	net_device_info self;
	bool group,local;
	if(length<ETH_HLEN||!ethernet_address_valid(h->source))return EPROTO;
	if(netdev_get_info(master,&self)||!(self.flags&NETDEV_F_UP))return ENETDOWN;
	// from where it says it is, unless it says it is the bridge
	if(memcmp(h->source,self.dev_addr,ETH_ALEN))learn(bridge_of(master),h->source,port->ifindex);
	group=h->destination[0]&1;
	local=group||!memcmp(h->destination,self.dev_addr,ETH_ALEN);
	if(group&&!link_local(h->destination))forward(master,port,0,frame,length);
	else if(!group&&!local){
		uint32_t to=where(bridge_of(master),h->destination);
		if(to!=port->ifindex)forward(master,port,to,frame,length);
	}
	return local?ethernet_receive_info(master,frame,length,info):0;
}

static int bridge_open(net_device*dev){
	return netdev_set_carrier(dev,true);
}

static int bridge_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int bridge_xmit(net_device*dev,const void*frame,size_t length){
	const ethernet_header*h=frame;
	uint32_t to=0;
	if(length<ETH_HLEN)return EINVAL;
	if(!(h->destination[0]&1))to=where(bridge_of(dev),h->destination);
	forward(dev,NULL,to,frame,length);
	return 0;
}

const net_device_ops link_bridge_ops={
	.open=bridge_open,
	.stop=bridge_stop,
	.start_xmit=bridge_xmit,
	.set_mtu=link_set_mtu,
	.set_mac_address=link_set_address,
};

int link_bridge_fdb(net_device*dev,ipcbus_writer*w){
	uint64_t now=timer_read_milliseconds();
	bridge*b=bridge_of(dev);
	size_t n=0;
	// each copied out under the lock, written with none held
	struct{
		uint8_t address[ETH_ALEN];
		uint32_t ifindex;
		uint64_t age;
	}*all;
	spinlock_lock(&b->lock);
	n=b->count;
	spinlock_unlock(&b->lock);
	if(!(all=calloc(n?n:1,sizeof(*all))))return ENOMEM;
	spinlock_lock(&b->lock);
	n=MIN(n,b->count);
	for(size_t i=0,k=0;i<FDB_BUCKETS&&k<n;i++)for(fdb_entry*e=b->bucket[i];e&&k<n;e=e->next){
		if(stale(e,now))continue;
		memcpy(all[k].address,e->address,ETH_ALEN);
		all[k].ifindex=e->ifindex;
		all[k].age=now-e->seen;
		k++;
	}
	spinlock_unlock(&b->lock);
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<n&&all[i].ifindex;i++){
		char address[18];
		net_device*port=netdev_get_by_index(all[i].ifindex);
		snprintf(address,sizeof(address),"%02x:%02x:%02x:%02x:%02x:%02x",
			all[i].address[0],all[i].address[1],all[i].address[2],
			all[i].address[3],all[i].address[4],all[i].address[5]);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"address");
		ipcbus_write_string(w,address);
		if(port){
			ipcbus_write_key(w,"port");
			ipcbus_write_string(w,port->name);
			netdev_put(port);
		}
		ipcbus_write_key(w,"age-ms");
		ipcbus_write_int(w,(int64_t)all[i].age);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	free(all);
	return 0;
}
