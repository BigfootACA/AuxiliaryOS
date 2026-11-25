// SPDX-License-Identifier: GPL-2.0-only
#include<monocypher.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/ip.h>
#include<linux/if_ether.h>
#include<kernel/crypt/blake2s.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/udp.h>
#include<kernel/time/timer.h>
#include"wireguard.h"

struct wg_packet{
	list node;
	size_t length;
	uint8_t data[];
};

static_assert(sizeof(struct wg_init)==148,"WireGuard initiation size");
static_assert(sizeof(struct wg_response)==92,"WireGuard response size");
static_assert(sizeof(struct wg_cookie)==64,"WireGuard cookie size");
static_assert(sizeof(struct wg_data)==16,"WireGuard data header size");

static void kick(struct wg_device*w){
	uintn_t flags=spinlock_lock_irqsave(&w->queue_lock);
	if(w->active)schedule_work(&w->work);
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
}

static void udp_ready(void*data){
	kick(data);
}

static void retry_work(work_struct*work){
	struct wg_device*w=container_of(to_delayed_work(work),struct wg_device,timer);
	kick(w);
}

static int send_udp(struct wg_device*w,const void*data,size_t length){
	socket_iovec iov={.base=(uintn_t)data,.length=length};
	socket_message msg={.iov=&iov,.iov_count=1,.length=length,.flags=MSG_DONTWAIT};
	size_t sent;
	return socket_sendmsg(w->udp,&msg,&sent);
}

static void drop_queue(struct wg_device*w){
	list_queue queue;
	list*node;
	uintn_t flags=spinlock_lock_irqsave(&w->queue_lock);
	queue=w->queue;
	w->queue=(list_queue)list_queue_initiator;
	w->queued=0;
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
	while((node=list_queue_pop(&queue))){
		struct wg_packet*p=container_of(node,struct wg_packet,node);
		explicit_bzero(p->data,p->length);
		free(p);
	}
}

static bool inner_packet(const void*data,size_t length,uint32_t src,uint32_t dst,size_t*total){
	struct iphdr h;
	if(length<sizeof(h))return false;
	memcpy(&h,data,sizeof(h));
	*total=ntohs(h.tot_len);
	return h.version==4&&h.ihl>=5&&(size_t)h.ihl*4<=*total&&*total<=length&&
		h.saddr==src&&h.daddr==dst;
}

static int xmit(net_device*dev,uint16_t protocol,const void*data,size_t length){
	struct wg_device*w=dev->private;
	struct wg_packet*p;
	size_t total;
	uintn_t flags;
	int r=0;
	if(protocol!=ETH_P_IP)return SETERR(EAFNOSUPPORT);
	if(length>WG_MTU)return SETERR(EMSGSIZE);
	if(!inner_packet(data,length,w->address,w->allowed_ip,&total)||total!=length)
		return SETERR(EACCES);
	if(!(p=malloc(sizeof(*p)+length)))return SETERR(ENOMEM);
	p->length=length;
	memcpy(p->data,data,length);
	flags=spinlock_lock_irqsave(&w->queue_lock);
	if(!w->active)r=ENETDOWN;
	else if(w->queued>=WG_QUEUE_MAX)r=ENOBUFS;
	else{
		list_queue_push(&w->queue,&p->node);
		w->queued++;
		schedule_work(&w->work);
	}
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
	if(r){
		explicit_bzero(p->data,length);
		free(p);
	}
	return r;
}

static int xmit_ipv4(net_device*dev,const void*data,size_t length){
	return xmit(dev,ETH_P_IP,data,length);
}

static void send_data(struct wg_device*w,const void*data,size_t length,size_t mtu){
	struct wg_session*s=w->current;
	struct wg_data h={
		.type=htole32(WG_DATA),.receiver=s->remote,.counter=htole64(s->sent),
	};
	uint8_t*box=w->tx_buf+sizeof(h);
	size_t padded=MIN((length+15)&~(size_t)15,mtu);
	memcpy(w->tx_buf,&h,sizeof(h));
	if(length)memcpy(box,data,length);
	memset(box+length,0,padded-length);
	/* A failed send still consumes the nonce. */
	wg_aead_seal(box,box,padded,s->tx,s->sent++,NULL,0);
	(void)send_udp(w,w->tx_buf,sizeof(h)+padded+WG_TAG_SIZE);
}

static bool index_unused(struct wg_device*w,uint32_t index){
	if(!index||index==w->handshake.index)return false;
	for(size_t i=0;i<ARRAY_SIZE(w->sessions);i++)
		if(w->sessions[i].valid&&w->sessions[i].local==index)return false;
	return true;
}

static int new_ephemeral(struct wg_device*w,uint8_t ephemeral[32],uint32_t*sender){
	uint8_t bytes[36];
	int r=hwrng_read_random(bytes,sizeof(bytes),true);
	if(!r){
		memcpy(sender,bytes+32,4);
		if(index_unused(w,*sender))memcpy(ephemeral,bytes,32);
		else r=EAGAIN;
	}
	explicit_bzero(bytes,sizeof(bytes));
	return r;
}

static void initiate(struct wg_device*w,uint64_t now){
	struct wg_init msg={.type=htole32(WG_INIT)};
	struct wg_handshake hs={0};
	struct timespec wall;
	uint8_t stamp[12];
	uint64_t seconds;
	uint32_t nanos;
	w->last_init=now;
	if(new_ephemeral(w,hs.ephemeral,&msg.sender))goto out;
	if(kernel_clock_gettime(CLOCK_REALTIME,&wall))goto out;
	seconds=htobe64(UINT64_C(0x400000000000000a)+(uint64_t)wall.tv_sec);
	nanos=htobe32((uint32_t)wall.tv_nsec&~((UINT32_C(1)<<24)-1));
	memcpy(stamp,&seconds,sizeof(seconds));
	memcpy(stamp+8,&nanos,sizeof(nanos));
	if(!wg_noise_initiate(&w->peer.id,&msg,&hs.noise,hs.ephemeral,stamp))goto out;
	if(w->cookie_until>now){
		struct blake2s_ctx mac;
		blake2s_init(&mac,16,w->cookie,sizeof(w->cookie));
		blake2s_update(&mac,&msg,offsetof(struct wg_init,mac2));
		blake2s_final(&mac,msg.mac2);
	}
	memcpy(hs.mac1,msg.mac1,sizeof(hs.mac1));
	hs.index=msg.sender;
	w->handshake=hs;
	(void)send_udp(w,&msg,sizeof(msg));
out:
	explicit_bzero(&hs,sizeof(hs));
}

static bool check_mac(const struct wg_device*w,const void*msg,size_t mac_offset){
	uint8_t mac[16];
	wg_mac(mac,w->peer.id.mac_in,msg,mac_offset);
	return !crypto_verify16(mac,(const uint8_t*)msg+mac_offset);
}

static void set_current(struct wg_device*w,struct wg_session*s){
	if(w->previous)explicit_bzero(w->previous,sizeof(*w->previous));
	w->previous=w->current;
	w->current=s;
	__atomic_store_n(&w->established,true,__ATOMIC_RELEASE);
}

static struct wg_session*free_session(struct wg_device*w){
	for(size_t i=0;i<ARRAY_SIZE(w->sessions);i++)
		if(!w->sessions[i].valid)return &w->sessions[i];
	return NULL;
}

static void receive_init(struct wg_device*w,const struct wg_init*msg,uint64_t now){
	struct wg_response reply={.type=htole32(WG_RESPONSE),.receiver=msg->sender};
	struct wg_session s={0},*next;
	uint8_t ephemeral[32];
	if(!msg->sender||!check_mac(w,msg,offsetof(struct wg_init,mac1)))return;
	if(w->peer.last_response&&now-w->peer.last_response<WG_INIT_RATE_MS)return;
	if(new_ephemeral(w,ephemeral,&reply.sender))return;
	if(wg_noise_reply(&w->peer.id,msg,&reply,ephemeral,w->timestamp,&s)){
		w->peer.last_response=now;
		next=w->pending?:free_session(w);
		/* current and previous can occupy at most two of the three slots. */
		if(next){
			s.local=reply.sender;
			s.remote=msg->sender;
			s.born=now;
			s.valid=true;
			*next=s;
			w->pending=next;
			(void)send_udp(w,&reply,sizeof(reply));
		}
	}
	explicit_bzero(ephemeral,sizeof(ephemeral));
	explicit_bzero(&s,sizeof(s));
}

static void receive_response(struct wg_device*w,const struct wg_response*msg,uint64_t now){
	struct wg_session s={0},*next;
	if(!msg->sender||!w->handshake.index||msg->receiver!=w->handshake.index||
	   now-w->last_init>WG_RETRY_MS||
	   !check_mac(w,msg,offsetof(struct wg_response,mac1)))return;
	if(!wg_noise_finish(&w->peer.id,&w->handshake,msg,&s))goto out;
	next=free_session(w)?:w->previous;
	if(next){
		if(next==w->previous)w->previous=NULL;
		s.local=msg->receiver;
		s.remote=msg->sender;
		s.born=now;
		s.initiator=s.valid=true;
		*next=s;
		set_current(w,next);
		explicit_bzero(&w->handshake,sizeof(w->handshake));
		w->tries=0;
		send_data(w,NULL,0,0);
	}
out:
	explicit_bzero(&s,sizeof(s));
}

static void receive_cookie(struct wg_device*w,const struct wg_cookie*msg,uint64_t now){
	uint8_t cookie[16];
	if(!w->handshake.index||msg->receiver!=w->handshake.index)return;
	if(!crypto_aead_unlock(cookie,msg->box+16,w->peer.id.cookie_key,msg->nonce,
		w->handshake.mac1,16,msg->box,16)){
		memcpy(w->cookie,cookie,sizeof(cookie));
		w->cookie_until=now+WG_COOKIE_MS;
	}
	explicit_bzero(cookie,sizeof(cookie));
}

static void receive_data(struct wg_device*w,uint8_t*data,size_t length){
	struct wg_data h;
	struct wg_session*s=NULL;
	uint64_t counter;
	uint8_t*plain=data+sizeof(h);
	size_t total;
	memcpy(&h,data,sizeof(h));
	for(size_t i=0;i<ARRAY_SIZE(w->sessions);i++)
		if(w->sessions[i].valid&&w->sessions[i].local==h.receiver){
			s=&w->sessions[i];
			break;
		}
	counter=le64toh(h.counter);
	if(!s||counter>=WG_REJECT_MESSAGES||
	   (counter<s->highest&&s->highest-counter>WG_COUNTER_WINDOW))return;
	if(!wg_aead_open(plain,plain,length-sizeof(h),s->rx,counter,NULL,0)||
	   !wg_replay_accept(s,counter))return;
	if(s==w->pending){
		w->pending=NULL;
		set_current(w,s);
		explicit_bzero(&w->handshake,sizeof(w->handshake));
		w->tries=0;
	}
	length-=sizeof(h)+WG_TAG_SIZE;
	if(length&&inner_packet(plain,length,w->allowed_ip,w->address,&total)&&length-total<=15)
		(void)netdev_receive(w->dev,ETH_P_IP,plain,total);
}

static bool receive_one(struct wg_device*w,uint64_t now){
	socket_iovec iov={.base=(uintn_t)w->rx_buf,.length=sizeof(w->rx_buf)};
	socket_message msg={.iov=&iov,.iov_count=1,.length=iov.length,.flags=MSG_DONTWAIT};
	uint32_t type;
	size_t got;
	if(socket_recvmsg(w->udp,&msg,&got))return false;
	if(got<sizeof(type)||(msg.result_flags&MSG_TRUNC))return true;
	memcpy(&type,w->rx_buf,sizeof(type));
	switch(le32toh(type)){
		case WG_INIT:
			if(got==sizeof(struct wg_init)){
				struct wg_init m;
				memcpy(&m,w->rx_buf,sizeof(m));receive_init(w,&m,now);
			}
			break;
		case WG_RESPONSE:
			if(got==sizeof(struct wg_response)){
				struct wg_response m;
				memcpy(&m,w->rx_buf,sizeof(m));receive_response(w,&m,now);
			}
			break;
		case WG_COOKIE:
			if(got==sizeof(struct wg_cookie)){
				struct wg_cookie m;
				memcpy(&m,w->rx_buf,sizeof(m));receive_cookie(w,&m,now);
			}
			break;
		case WG_DATA:
			if(got>=sizeof(struct wg_data)+WG_TAG_SIZE)receive_data(w,w->rx_buf,got);
			explicit_bzero(w->rx_buf,got);
			break;
	}
	return true;
}

static void expire(struct wg_device*w,uint64_t now){
	for(size_t i=0;i<ARRAY_SIZE(w->sessions);i++){
		struct wg_session*s=&w->sessions[i];
		if(!s->valid||now-s->born<WG_REJECT_MS)continue;
		if(s==w->current){
			w->current=NULL;
			__atomic_store_n(&w->established,false,__ATOMIC_RELEASE);
		}
		if(s==w->pending)w->pending=NULL;
		if(s==w->previous)w->previous=NULL;
		explicit_bzero(s,sizeof(*s));
	}
	if(w->cookie_until&&w->cookie_until<=now){
		w->cookie_until=0;
		explicit_bzero(w->cookie,sizeof(w->cookie));
	}
}

static void process(work_struct*work){
	struct wg_device*w=container_of_work(work,struct wg_device,work);
	uint64_t now=timer_read_milliseconds(),deadline=UINT64_MAX;
	uintn_t flags;
	unsigned budget=WG_QUEUE_MAX;
	bool can_tx,has_queue;
	net_device_info info;
	if(netdev_get_info(w->dev,&info))return;
	expire(w,now);
	while(budget&&receive_one(w,now))budget--;
	if(!budget)kick(w);
	can_tx=w->current&&w->current->sent<WG_REJECT_MESSAGES;
	for(unsigned i=0;can_tx&&i<WG_QUEUE_MAX;i++){
		struct wg_packet*p;
		list*node;
		flags=spinlock_lock_irqsave(&w->queue_lock);
		node=list_queue_pop(&w->queue);
		if(node)w->queued--;
		spinlock_unlock_irqrestore(&w->queue_lock,flags);
		if(!node)break;
		p=container_of(node,struct wg_packet,node);
		if(p->length<=info.mtu)send_data(w,p->data,p->length,info.mtu);
		explicit_bzero(p->data,p->length);
		free(p);
		can_tx=w->current->sent<WG_REJECT_MESSAGES;
	}
	flags=spinlock_lock_irqsave(&w->queue_lock);
	has_queue=w->queued!=0;
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
	if(!w->tries&&((!can_tx&&has_queue)||(w->current&&w->current->initiator&&
	   (now-w->current->born>=WG_REKEY_MS||w->current->sent>=WG_REKEY_MESSAGES))))
		w->tries=1;
	if(w->tries){
		if(!w->last_init||now-w->last_init>=WG_RETRY_MS){
			if(w->tries>WG_RETRIES){
				if(!can_tx)drop_queue(w);
				explicit_bzero(&w->handshake,sizeof(w->handshake));
				w->tries=0;
			}else{
				initiate(w,now);
				w->tries++;
			}
		}
		if(w->tries)deadline=w->last_init+WG_RETRY_MS;
	}
	for(size_t i=0;i<ARRAY_SIZE(w->sessions);i++)
		if(w->sessions[i].valid)deadline=MIN(deadline,w->sessions[i].born+WG_REJECT_MS);
	if(w->cookie_until)deadline=MIN(deadline,w->cookie_until);
	flags=spinlock_lock_irqsave(&w->queue_lock);
	if(w->active&&deadline!=UINT64_MAX)
		mod_delayed_work(system_wq,&w->timer,deadline>now?deadline-now:1);
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
}

static int open_link(net_device*dev){
	struct wg_device*w=dev->private;
	struct sockaddr_in ep={.sin_family=AF_INET,.sin_port=htons(w->listen_port)};
	socket_address addr={.length=sizeof(ep)};
	uintn_t flags;
	int r;
	if((r=socket_create_file(AF_INET,SOCK_DGRAM,IPPROTO_UDP,&w->udp_file)))return r;
	w->udp=socket_from_file(w->udp_file);
	if((r=w->udp->ops->set_bound_ifindex(w->udp,w->underlay->ifindex)))goto fail;
	memcpy(addr.data,&ep,sizeof(ep));
	if((r=socket_bind(w->udp,&addr)))goto fail;
	ep.sin_addr.s_addr=w->endpoint;
	ep.sin_port=htons(w->endpoint_port);
	memcpy(addr.data,&ep,sizeof(ep));
	if((r=socket_connect(w->udp,&addr,MSG_DONTWAIT)))goto fail;
	flags=spinlock_lock_irqsave(&w->queue_lock);
	w->active=true;
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
	udp_set_data_ready(w->udp,udp_ready,w);
	return netdev_set_carrier(dev,true);
fail:
	file_unref(w->udp_file);w->udp_file=NULL;w->udp=NULL;
	return r;
}

static int stop_link(net_device*dev){
	struct wg_device*w=dev->private;
	uintn_t flags=spinlock_lock_irqsave(&w->queue_lock);
	w->active=false;
	spinlock_unlock_irqrestore(&w->queue_lock,flags);
	if(w->udp)udp_set_data_ready(w->udp,NULL,NULL);
	cancel_delayed_work_sync(&w->timer);
	cancel_work_sync(&w->work);
	if(w->udp_file)file_unref(w->udp_file);
	w->udp_file=NULL;w->udp=NULL;
	drop_queue(w);
	explicit_bzero(w->sessions,sizeof(w->sessions));
	explicit_bzero(&w->handshake,sizeof(w->handshake));
	explicit_bzero(w->cookie,sizeof(w->cookie));
	w->current=w->pending=w->previous=NULL;
	w->cookie_until=w->last_init=w->peer.last_response=0;
	w->tries=0;
	__atomic_store_n(&w->established,false,__ATOMIC_RELEASE);
	return netdev_set_carrier(dev,false);
}

static int set_mtu(net_device*dev,uint32_t mtu){
	struct wg_device*w=dev->private;
	net_device_info underlay;
	if(netdev_get_info(w->underlay,&underlay))return SETERR(ENODEV);
	return mtu>=68&&mtu<=WG_MTU&&mtu+60<=underlay.mtu?0:SETERR(EINVAL);
}

static const net_device_ops wg_ops={
	.open=open_link,
	.stop=stop_link,
	.start_xmit_protocol=xmit,
	.start_xmit=xmit_ipv4,
	.set_mtu=set_mtu,
	.link_kind="wireguard",
};

int wg_create(const struct wg_config*cfg,net_device**out){
	net_device *underlay,*dev;
	net_device_info info;
	struct wg_device*w;
	ipv4_route_info route={.netmask=UINT32_MAX,.flags=RTF_UP|RTF_HOST};
	int r;
	if(!(underlay=netdev_get_by_name(cfg->underlay)))return SETERR(ENODEV);
	if(netdev_get_info(underlay,&info)||(info.type!=ARPHRD_ETHER&&info.type!=ARPHRD_LOOPBACK)||
	   info.mtu<128){
		r=EINVAL;goto fail_underlay;
	}
	if(ipv4_address_is_local(cfg->address)||ipv4_address_is_local(cfg->allowed_ip)){
		r=EADDRINUSE;goto fail_underlay;
	}
	if(!(dev=netdev_alloc(sizeof(*w),cfg->name,&wg_ops))){
		r=errno;goto fail_underlay;
	}
	w=dev->private;
	w->dev=dev;
	w->underlay=underlay;
	w->address=cfg->address;
	w->allowed_ip=cfg->allowed_ip;
	w->endpoint=cfg->endpoint;
	w->listen_port=cfg->listen_port;
	w->endpoint_port=cfg->endpoint_port;
	spinlock_init(&w->queue_lock);
	INIT_WORK(&w->work,process);
	INIT_DELAYED_WORK(&w->timer,retry_work);
	if(!wg_identity_init(&w->peer.id,cfg->secret,cfg->peer)){r=EINVAL;goto fail;}
	dev->type=ARPHRD_NONE;
	dev->flags=NETDEV_F_POINTOPOINT|NETDEV_F_NOARP;
	dev->mtu=MIN(WG_MTU,info.mtu-60);
	dev->no_queue=true;
	if((r=netdev_register(dev)))goto fail;
	route.ifindex=dev->ifindex;
	route.destination=cfg->allowed_ip;
	route.source=cfg->address;
	if((r=ipv4_address_add(dev,cfg->address,UINT32_MAX,0))||
	   (r=ipv4_route_add(&route))||(r=netdev_set_up(dev,true))){
		(void)netdev_unregister_uninterruptible(dev);
		goto fail;
	}
	*out=dev;
	return 0;
fail:
	explicit_bzero(&w->peer.id,sizeof(w->peer.id));
	w->peer.last_response=0;
	netdev_put(dev);
fail_underlay:
	netdev_put(underlay);
	return SETERR(r);
}

int wg_destroy(net_device*dev){
	struct wg_device*w=dev->private;
	int r=netdev_unregister_uninterruptible(dev);
	if(r&&r!=ENOENT)return r;
	explicit_bzero(&w->peer.id,sizeof(w->peer.id));
	w->peer.last_response=0;
	netdev_put(w->underlay);
	netdev_put(dev);
	return 0;
}
