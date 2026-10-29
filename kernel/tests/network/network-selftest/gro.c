/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "network-selftest"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<linux/ipv6.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/gro.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include"network-selftest-private.h"

typedef struct gro_test{
	net_device*dev;
	unsigned delivered,segments,invalid;
	size_t payload,last_length;
	uint16_t last_segments;
	uint8_t last_flags;
}gro_test;

static int gro_test_open(net_device*dev){return netdev_set_carrier(dev,true);}
static int gro_test_stop(net_device*dev){return netdev_set_carrier(dev,false);}
static int gro_test_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;
	(void)packet;
	(void)length;
	return 0;
}

static const net_device_ops gro_test_ops={
	.open=gro_test_open,.stop=gro_test_stop,.start_xmit=gro_test_xmit,
};

static int gro_test_receive(net_device*dev,uint16_t protocol,const void*packet,
	size_t length,const net_packet_info*info,void*private
){
	gro_test*test=private;
	const uint8_t*wire=packet,*tcp;
	inet_flow flow={0};
	size_t header,tcp_header;
	uint16_t checksum;
	uint32_t sequence;
	bool invalid=false;

	if(dev!=test->dev)
		return ENOPROTOOPT;
	if(protocol==ETH_P_IP){
		struct iphdr ip;

		if(length<sizeof(ip))
			return ENOPROTOOPT;
		memcpy(&ip,packet,sizeof(ip));
		header=ip.ihl*4U;
		invalid=ntohs(ip.tot_len)!=length||internet_checksum(packet,header);
		inet_address_set_ipv4(&flow.local.address,ip.saddr);
		inet_address_set_ipv4(&flow.remote.address,ip.daddr);
	}else if(protocol==ETH_P_IPV6){
		struct ipv6hdr ip;

		if(length<sizeof(ip))
			return ENOPROTOOPT;
		memcpy(&ip,packet,sizeof(ip));
		header=sizeof(ip);
		invalid=header+ntohs(ip.payload_len)!=length;
		inet_address_set_ipv6(&flow.local.address,ip.saddr.s6_addr);
		inet_address_set_ipv6(&flow.remote.address,ip.daddr.s6_addr);
	}else
		return ENOPROTOOPT;
	if(length<header+sizeof(struct tcphdr))
		return ENOPROTOOPT;
	tcp=wire+header;
	tcp_header=(tcp[12]>>4U)*4U;
	invalid|=inet_flow_checksum(&flow,IPPROTO_TCP,tcp,length-header,&checksum)||checksum;
	memcpy(&sequence,tcp+4,4);
	sequence=ntohl(sequence);
	for(size_t i=header+tcp_header;i<length;i++)
		invalid|=wire[i]!=(uint8_t)(sequence+i-header-tcp_header);
	test->delivered++;
	test->segments+=info&&info->rx_segments?info->rx_segments:1;
	test->payload+=length-header-tcp_header;
	test->last_length=length;
	test->last_segments=info?info->rx_segments:0;
	test->last_flags=tcp[13];
	if(info&&info->rx_segments>1){
		invalid|=info->offload.checksum_state!=NETDEV_CHECKSUM_VALIDATED||
			!info->offload.gso_size||info->rx_wire_length<length;
	}
	if(invalid)
		test->invalid++;
	return 0;
}

static size_t gro_test_frame(uint8_t*frame,net_device*dev,bool ipv6,
	uint16_t port,uint32_t sequence,size_t payload,uint8_t flags,bool options
){
	ethernet_header*eth=(ethernet_header*)frame;
	inet_flow flow={0};
	size_t header=ipv6?40:20,tcp_header=options?24:20;
	size_t length=header+tcp_header+payload;
	uint8_t*wire=frame+ETH_HLEN,*tcp=wire+header;
	uint16_t value;
	uint32_t word;

	memset(frame,0,ETH_HLEN+length);
	memcpy(eth->destination,dev->dev_addr,ETH_ALEN);
	memcpy(eth->source,(uint8_t[]){2,0,0,0,0,2},ETH_ALEN);
	eth->protocol=htons(ipv6?ETH_P_IPV6:ETH_P_IP);
	if(ipv6){
		struct ipv6hdr*ip=(struct ipv6hdr*)wire;

		ip->version=6;
		ip->payload_len=htons((uint16_t)(length-header));
		ip->nexthdr=IPPROTO_TCP;
		ip->hop_limit=64;
		ip->saddr.s6_addr[0]=0x20;
		ip->saddr.s6_addr[1]=1;
		ip->saddr.s6_addr[15]=1;
		ip->daddr=ip->saddr;
		ip->daddr.s6_addr[15]=2;
		inet_address_set_ipv6(&flow.local.address,ip->saddr.s6_addr);
		inet_address_set_ipv6(&flow.remote.address,ip->daddr.s6_addr);
	}else{
		struct iphdr*ip=(struct iphdr*)wire;

		ip->version=4;
		ip->ihl=5;
		ip->tot_len=htons((uint16_t)length);
		ip->frag_off=htons(IP_DF);
		ip->ttl=64;
		ip->protocol=IPPROTO_TCP;
		ip->saddr=htonl(0xc6120001U);
		ip->daddr=htonl(0xc6120002U);
		ip->check=internet_checksum(wire,header);
		inet_address_set_ipv4(&flow.local.address,ip->saddr);
		inet_address_set_ipv4(&flow.remote.address,ip->daddr);
	}
	value=htons(port);
	memcpy(tcp,&value,2);
	value=htons(5218);
	memcpy(tcp+2,&value,2);
	word=htonl(sequence);
	memcpy(tcp+4,&word,4);
	word=htonl(100);
	memcpy(tcp+8,&word,4);
	tcp[12]=(uint8_t)(tcp_header/4U)<<4U;
	tcp[13]=flags;
	value=htons(65535);
	memcpy(tcp+14,&value,2);
	if(options)
		memset(tcp+20,1,4);
	for(size_t i=0;i<payload;i++)
		tcp[tcp_header+i]=(uint8_t)(sequence+i);
	(void)inet_flow_checksum(&flow,IPPROTO_TCP,tcp,tcp_header+payload,&value);
	memcpy(tcp+16,&value,2);
	return ETH_HLEN+length;
}

int network_selftest_gro(void){
	net_device*dev=netdev_alloc(0,"ngro0",&gro_test_ops);
	gro_test test={.dev=dev};
	net_packet_handler handler={
		.protocol=NET_PROTOCOL_ALL,.receive=gro_test_receive,.private=&test,
	};
	net_gro gro={0};
	uint8_t*frame=malloc(ETH_FRAME_LEN);
	unsigned checks=0;
	int failed=0;
	size_t length;
	bool registered=false,attached=false;
	#define check(_condition,_message) do{ \
		checks++; \
		NETWORK_SELFTEST_CHECK(failed,(_condition),(_message)); \
	}while(0)
	check(dev&&frame,"allocate GRO fixture");
	if(!dev||!frame)
		goto done;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=ETH_ALEN;
	memcpy(dev->dev_addr,(uint8_t[]){2,0,0,0,0,1},ETH_ALEN);
	registered=netdev_register(dev)==0;
	check(registered,"register GRO interface");
	if(!registered)
		goto done;
	attached=net_packet_handler_register(&handler)==0;
	check(attached&&netdev_set_up(dev,true)==0,"attach GRO observer");
	if(!attached)
		goto done;
	for(unsigned family=0;family<2;family++){
		unsigned invalid=test.invalid;

		for(unsigned options=0;options<2;options++){
			unsigned before=test.delivered;
			uint64_t packets=dev->stats.rx_packets,bytes=dev->stats.rx_bytes;
			size_t wire_bytes=0;

			for(unsigned i=0;i<32;i++){
				length=gro_test_frame(frame,dev,family,1000,UINT32_MAX-999U+i*1000U,
					1000,TH_ACK,options);
				wire_bytes+=length-ETH_HLEN;
				check(!ethernet_gro_receive(&gro,dev,frame,length),"queue verified TCP segment");
				memset(frame,0xa5,length);
			}
			check(test.delivered==before,"hold segments until poll completion");
			net_gro_flush(&gro);
			check(test.delivered==before+1&&test.last_segments==32,
				"merge in-order segments across sequence wrap");
			check(dev->stats.rx_packets==packets+32&&dev->stats.rx_bytes==bytes+wire_bytes,
				"preserve original wire accounting");
			check(test.invalid==invalid,
				"owned aggregate retains payload and valid checksums");
			net_gro_flush(&gro);
			check(test.delivered==before+1,"empty flush is idempotent");
		}
		for(unsigned kind=0;kind<9;kind++){
			unsigned before=test.delivered;

			length=gro_test_frame(frame,dev,family,1000,1000,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue first boundary segment");
			length=gro_test_frame(frame,dev,family,kind==0?1001:1000,
				kind==1?1200:1100,kind==2?101:100,
				TH_ACK|(kind==3?TH_FIN:kind==4?TH_RST:kind==5?TH_SYN:0),kind==6);
			if(kind==7)
				frame[length-1]^=1;
			if(kind==8){
				/* A valid TCP checksum with different network attributes. */
				frame[ETH_HLEN+(family?7:8)]--;
				if(!family){
					memset(frame+ETH_HLEN+10,0,2);
					uint16_t sum=internet_checksum(frame+ETH_HLEN,20);

					memcpy(frame+ETH_HLEN+10,&sum,2);
				}
			}
			check(!ethernet_gro_receive(&gro,dev,frame,length),"deliver incompatible segment safely");
			net_gro_flush(&gro);
			check(test.delivered==before+2&&test.last_segments<=1,
				"do not merge flows, gaps, larger segments, flags, options or bad checksums");
		}
		unsigned before=test.delivered;

		for(unsigned i=0;i<3;i++){
			length=gro_test_frame(frame,dev,family,1000,1000+i*100,100,
				TH_ACK|(i==2?TH_PUSH:0),false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue final PSH segment");
		}
		check(test.delivered==before+1&&test.last_segments==3&&(test.last_flags&TH_PUSH),
			"append PSH then flush immediately");
		before=test.delivered;
		for(unsigned i=0;i<2;i++){
			for(unsigned flow=0;flow<4;flow++){
				length=gro_test_frame(frame,dev,family,1000+flow,1000+i*100,100,TH_ACK,false);
				check(!ethernet_gro_receive(&gro,dev,frame,length),"queue interleaved flow");
			}
		}
		net_gro_flush(&gro);
		check(test.delivered==before+4&&test.last_segments==2,"merge independent interleaved flows");
		for(unsigned kind=0;kind<4;kind++){
			before=test.delivered;
			length=gro_test_frame(frame,dev,family,1000,1000,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),
				"hold data before unrelated control");
			length=gro_test_frame(frame,dev,family,1001,1000,0,
				TH_ACK|(kind==1?TH_FIN:kind==2?TH_RST:0),false);
			if(kind==3)
				frame[ETH_HLEN+(family?40:20)+16]^=1;
			check(!ethernet_gro_receive(&gro,dev,frame,length),
				"deliver unrelated control immediately");
			check(test.delivered==before+1,"unrelated control leaves data flow held");
			length=gro_test_frame(frame,dev,family,1000,1100,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),
				"append after unrelated control");
			net_gro_flush(&gro);
			check(test.delivered==before+2&&test.last_segments==2,
				"unrelated ACK, FIN, RST or bad checksum preserves aggregate");
		}
		before=test.delivered;
		length=gro_test_frame(frame,dev,family,1000,1000,100,TH_ACK,false);
		check(!ethernet_gro_receive(&gro,dev,frame,length),"hold data before matching ACK");
		length=gro_test_frame(frame,dev,family,1000,1100,0,TH_ACK,false);
		check(!ethernet_gro_receive(&gro,dev,frame,length),"deliver matching ACK");
		check(test.delivered==before+2,"matching ACK flushes held data first");
		net_gro_flush(&gro);
		check(test.delivered==before+2,"matching fallback retires the held entry");
		for(unsigned kind=0;kind<2;kind++){
			before=test.delivered;
			length=gro_test_frame(frame,dev,family,1000,1000,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),
				"hold data before unknown fallback");
			if(!kind){
				frame[12]=0x88;
				frame[13]=0xb5;
			}else
				length=ETH_HLEN+8;
			(void)ethernet_gro_receive(&gro,dev,frame,length);
			check(test.delivered==before+1,
				"unknown or truncated headers flush conservatively");
			net_gro_flush(&gro);
			check(test.delivered==before+1,"unknown fallback leaves no held flow");
		}
		before=test.delivered;
		for(unsigned i=0;i<NET_GRO_FLOWS+1;i++){
			length=gro_test_frame(frame,dev,family,2000+i,1000,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue bounded flow count");
		}
		net_gro_flush(&gro);
		check(test.delivered==before+NET_GRO_FLOWS+1,"flush full flow table without loss");
		before=test.delivered;
		for(unsigned i=0;i<2;i++){
			length=gro_test_frame(frame,dev,family,1000,1000+i*100,i?37:100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue short final segment");
		}
		check(test.delivered==before+1&&test.last_segments==2,"short final segment terminates aggregate");
		before=test.delivered;
		for(unsigned i=0;i<65;i++){
			length=gro_test_frame(frame,dev,family,1000,1000+i*100,100,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue bounded segment count");
		}
		net_gro_flush(&gro);
		check(test.delivered==before+2,"limit aggregate segment count");
		before=test.delivered;
		for(unsigned i=0;i<64;i++){
			length=gro_test_frame(frame,dev,family,1000,1000+i*1400,1400,TH_ACK,false);
			check(!ethernet_gro_receive(&gro,dev,frame,length),"queue bounded aggregate length");
		}
		net_gro_flush(&gro);
		check(test.delivered==before+2&&test.last_length<=UINT16_MAX,"limit aggregate IP length");
	}
	uint64_t packets=dev->stats.rx_packets,bytes=dev->stats.rx_bytes;

	length=gro_test_frame(frame,dev,false,1000,1000,1,TH_ACK,false);
	memset(frame+length,0,ETH_ZLEN-length);
	check(!ethernet_gro_receive(&gro,dev,frame,ETH_ZLEN),"hold padded tiny segment");
	net_gro_flush(&gro);
	check(test.last_length==41&&dev->stats.rx_packets==packets+1&&
		dev->stats.rx_bytes==bytes+ETH_ZLEN-ETH_HLEN,
		"single held segment retains wire padding accounting");
	/* The deliberately corrupt originals reach the observer but never merge. */
	check(test.invalid==4,"only the four corrupt original segments fail checksum validation");
done:
	net_gro_flush(&gro);
	if(attached)
		check(!net_packet_handler_unregister(&handler),"detach GRO observer");
	if(registered)
		check(!netdev_unregister(dev),"unregister GRO interface");
	if(dev)
		netdev_put(dev);
	free(frame);
	log_info("TCP GRO RAM self test done: %u checks, %d failures",checks,failed);
	#undef check
	return failed?EIO:0;
}
