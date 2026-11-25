// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "masquerade-selftest"
#include<errno.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/masquerade.h>
#include<kernel/net/socket.h>
#include<kernel/tests/selftest.h>
#include"../../../network/ipv4/ipv4-private.h"
#include"network-selftest-private.h"

typedef struct test_frame{
	uint8_t bytes[128];
	size_t length;
	unsigned packets;
}test_frame;

static int capture(net_device*dev,const void*data,size_t length){
	test_frame*frame=netdev_priv(dev);
	if(length>sizeof(frame->bytes))return EMSGSIZE;
	memcpy(frame->bytes,data,length);
	frame->length=length;
	frame->packets++;
	return 0;
}

static const net_device_ops test_ops={.start_xmit=capture};
static const uint8_t peer_mac[ETH_ALEN]={0x02,0,0,0,0,0x51};

static net_device*test_link(const char*name,uint32_t address){
	net_device*dev=netdev_alloc(sizeof(test_frame),name,&test_ops);
	if(!dev)return NULL;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	dev->dev_addr[0]=2;
	dev->dev_addr[5]=name[3];
	dev->no_queue=true;
	if(!netdev_register(dev)){
		if(!netdev_set_up(dev,true)&&!netdev_set_carrier(dev,true)&&
		   !ipv4_address_add(dev,address,htonl(0xffffff00U),0))
			return dev;
		netdev_unregister(dev);
	}
	netdev_put(dev);
	return NULL;
}

static uint16_t transport_checksum(const struct iphdr*ip,const void*data,size_t len){
	inet_flow flow={0};
	uint16_t sum=UINT16_MAX;
	inet_address_set_ipv4(&flow.local.address,ip->saddr);
	inet_address_set_ipv4(&flow.remote.address,ip->daddr);
	(void)inet_flow_checksum(&flow,ip->protocol,data,len,&sum);
	return sum;
}

static int inject(net_device*dev,uint8_t protocol,uint32_t src,uint32_t dst,
	uint16_t sport,uint16_t dport,uint8_t ttl,uint8_t flags,bool corrupt){
	struct{
		struct iphdr ip;
		union{
			struct udphdr udp;
			struct tcphdr tcp;
		}l4;
	}packet={.ip={.version=4,.ihl=5,.ttl=ttl,.protocol=protocol,.saddr=src,.daddr=dst}};
	size_t len;
	if(protocol==IPPROTO_UDP){
		len=sizeof(packet.l4.udp);
		packet.l4.udp.source=sport;
		packet.l4.udp.dest=dport;
		packet.l4.udp.len=htons((uint16_t)len);
		packet.l4.udp.check=transport_checksum(&packet.ip,&packet.l4,len)?:UINT16_MAX;
		if(corrupt)packet.l4.udp.dest^=htons(1);
	}else{
		len=sizeof(packet.l4.tcp);
		packet.l4.tcp.source=sport;
		packet.l4.tcp.dest=dport;
		packet.l4.tcp.doff=5;
		packet.l4.tcp.syn=!!(flags&TH_SYN);
		packet.l4.tcp.ack=!!(flags&TH_ACK);
		packet.l4.tcp.check=transport_checksum(&packet.ip,&packet.l4,len);
	}
	len+=sizeof(packet.ip);
	packet.ip.tot_len=htons((uint16_t)len);
	packet.ip.check=internet_checksum(&packet.ip,sizeof(packet.ip));
	return netdev_receive(dev,ETH_P_IP,&packet,len);
}

static uint16_t translated(test_frame*frame,uint32_t src,uint32_t dst,
	uint8_t protocol,uint16_t sport,uint16_t dport){
	struct iphdr header;
	uint16_t ports[2],ethertype;
	size_t total;
	const uint8_t*ip=frame->bytes+ETH_HLEN;
	const uint8_t*l4=ip+sizeof(header);
	if(frame->length<ETH_HLEN+sizeof(header)+sizeof(ports))return 0;
	memcpy(&ethertype,frame->bytes+12,sizeof(ethertype));
	memcpy(&header,ip,sizeof(header));
	memcpy(ports,l4,sizeof(ports));
	total=ntohs(header.tot_len);
	if(ethertype!=htons(ETH_P_IP)||header.ihl!=5||header.protocol!=protocol||
	   total<sizeof(header)+sizeof(ports)||total>frame->length-ETH_HLEN||
	   header.ttl!=63||header.saddr!=src||header.daddr!=dst||
	   (sport&&ports[0]!=sport)||(dport&&ports[1]!=dport)||
	   internet_checksum(ip,sizeof(header))||
	   transport_checksum(&header,l4,total-sizeof(header)))
		return 0;
	return ports[0];
}

static int bind_port(uint8_t protocol,uint32_t ip,in_port_t port){
	struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=port,.sin_addr={.s_addr=ip}};
	socket_address address={.length=sizeof(addr)};
	file*f=NULL;
	int r=socket_create_file(AF_INET,protocol==IPPROTO_TCP?SOCK_STREAM:SOCK_DGRAM,0,&f);
	if(r)return r;
	memcpy(address.data,&addr,sizeof(addr));
	r=socket_bind(socket_from_file(f),&address);
	file_unref(f);
	return r;
}

static int masquerade_selftest(void){
	const uint32_t gateway=htonl(0xc0000201),client=htonl(0xc0000202);
	const uint32_t client2=htonl(0xc0000203);
	const uint32_t external=htonl(0xc6336401),remote=htonl(0xc6336402);
	const uint32_t other=htonl(0xc6336403);
	const uint16_t sport=htons(12345),dport=htons(443);
	net_device*lan=test_link("mqt0",gateway),*wan=test_link("mqt1",external);
	test_frame *in,*out;
	unsigned sent,received;
	uint16_t mapped_udp=0;
	int failed=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	check(lan&&wan,"create isolated downstream and upstream Ethernet links");
	if(!lan||!wan)goto done;
	in=netdev_priv(lan);
	out=netdev_priv(wan);
	check(!ipv4_arp_set(lan,client,peer_mac,ATF_PERM)&&
	      !ipv4_arp_set(lan,client2,peer_mac,ATF_PERM)&&
	      !ipv4_arp_set(wan,remote,peer_mac,ATF_PERM),"install neighbours");
	(void)inject(lan,IPPROTO_UDP,client,remote,sport,dport,64,0,false);
	check(!out->packets,"forwarding is disabled by default");
	check(ipv4_masquerade_start(lan,lan,gateway,24,1)==EINVAL,
		"reject identical upstream and downstream");
	check(!ipv4_masquerade_start(lan,wan,gateway,24,1),"enable masquerade");
	check(ipv4_masquerade_start(lan,wan,gateway,24,2)==EBUSY,
		"another owner cannot replace an active policy");
	ipv4_masquerade_stop(2);
	const uint8_t protocols[]={IPPROTO_UDP,IPPROTO_TCP};
	for(size_t i=0;i<sizeof(protocols);i++){
		uint8_t protocol=protocols[i];
		uint16_t mapped;
		sent=out->packets;
		received=in->packets;
		(void)inject(lan,protocol,other,remote,sport,dport,64,TH_SYN,false);
		if(protocol==IPPROTO_UDP)
			(void)inject(lan,protocol,client,remote,sport,dport,64,0,true);
		else
			(void)inject(lan,protocol,client,remote,sport,dport,64,TH_ACK,false);
		(void)inject(lan,protocol,client,remote,sport,dport,1,TH_SYN,false);
		check(out->packets==sent,"reject spoofed, invalid or expired client packets");
		(void)inject(lan,protocol,client,remote,sport,dport,64,TH_SYN,false);
		mapped=translated(out,external,remote,protocol,0,dport);
		check(out->packets==sent+1&&mapped&&mapped!=sport,
			"forward with source masquerade, decremented TTL and valid checksums");
		if(!mapped)continue;
		if(protocol==IPPROTO_UDP)mapped_udp=mapped;
		check(bind_port(protocol,external,mapped)==EADDRINUSE,
			"prevent a local socket from taking a translated port");
		(void)inject(wan,protocol,other,external,dport,mapped,64,TH_SYN|TH_ACK,false);
		check(in->packets==received,"drop replies from an unrelated remote");
		(void)inject(wan,protocol,remote,external,dport,mapped,64,TH_SYN|TH_ACK,false);
		check(in->packets==received+1&&translated(in,remote,client,protocol,dport,sport),
			"reverse matching translation and update checksums");
	}
	ipv4_masquerade_stop(1);
	if(mapped_udp)
		check(!bind_port(IPPROTO_UDP,external,mapped_udp),"stop releases translated ports");
	check(!ipv4_masquerade_start(lan,wan,gateway,24,1),
		"reset masquerade for per-client flow quotas");
	for(size_t i=0;i<sizeof(protocols);i++){
		uint8_t protocol=protocols[i];
		sent=out->packets;
		for(unsigned j=0;j<IPV4_MASQUERADE_CLIENT_FLOW_MAX;j++)
			(void)inject(lan,protocol,client,remote,sport,
				htons((uint16_t)(10000+j)),64,TH_SYN,false);
		check(out->packets-sent==IPV4_MASQUERADE_CLIENT_FLOW_MAX,
			"limit one LAN client to a fixed share of protocol flows");
		sent=out->packets;
		(void)inject(lan,protocol,client,remote,sport,htons(20000),
			64,TH_SYN,false);
		check(out->packets==sent,"reject flows beyond a client quota");
		(void)inject(lan,protocol,client2,remote,sport,htons(20001),
			64,TH_SYN,false);
		check(out->packets==sent+1,
			"allow another LAN client after one client fills its quota");
	}
	ipv4_masquerade_stop(1);
	sent=out->packets;
	(void)inject(lan,IPPROTO_UDP,client,remote,sport,dport,64,0,false);
	check(out->packets==sent,"stop removes forwarding");
done:
	if(lan){netdev_unregister(lan);netdev_put(lan);}
	if(wan){netdev_unregister(wan);netdev_put(wan);}
	log_info("masquerade self test: %d failures",failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipv4_masquerade,"ipv4-masquerade","IPv4 masquerade",masquerade_selftest,SELFTEST_DEFAULT);
