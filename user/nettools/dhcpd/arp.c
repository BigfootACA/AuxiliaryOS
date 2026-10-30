/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<net/if.h>
#include<string.h>
#include<sys/socket.h>
#include<unistd.h>
#include"dhcpd.h"

static void put16(uint8_t*p,uint16_t value){
	p[0]=(uint8_t)(value>>8);p[1]=(uint8_t)value;
}

static uint16_t get16(const uint8_t*p){
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
}

static int bind_link(dhcp_client*c,int socket){
	struct sockaddr_ll address={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_ARP),.sll_ifindex=(int)c->ifindex};
	return bind(socket,(struct sockaddr*)&address,sizeof(address));
}

int dhcp_arp_open(dhcp_client*c){
	if(c->arp_socket>=0)return 0;
	c->arp_socket=socket(AF_PACKET,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,
		htons(ETH_P_ARP));
	if(c->arp_socket<0)return errno;
	if(bind_link(c,c->arp_socket)<0){
		int r=errno;
		close(c->arp_socket);c->arp_socket=-1;return r;
	}
	return 0;
}

int dhcp_arp_probe(dhcp_client*c,uint32_t address){
	struct sockaddr_ll target={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_ARP),.sll_ifindex=(int)c->ifindex,
		.sll_halen=ETH_ALEN,.sll_addr={0xff,0xff,0xff,0xff,0xff,0xff}};
	uint8_t packet[28];
	uint32_t wire=htonl(address);
	ssize_t wrote;
	if(c->arp_socket<0)return EBADF;
	memset(packet,0,sizeof(packet));
	put16(packet,1);put16(packet+2,ETH_P_IP);
	packet[4]=6;packet[5]=4;put16(packet+6,1);
	memcpy(packet+8,c->hardware,6);
	memcpy(packet+18,c->hardware,6);
	memcpy(packet+24,&wire,sizeof(wire));
	wrote=sendto(c->arp_socket,packet,sizeof(packet),0,
		(struct sockaddr*)&target,sizeof(target));
	return wrote==(ssize_t)sizeof(packet)?0:errno;
}

int dhcp_arp_check(dhcp_client*c,uint32_t address,bool*conflict){
	uint8_t packet[128];
	uint32_t wire=htonl(address);
	*conflict=false;
	for(;;){
		ssize_t got=recv(c->arp_socket,packet,sizeof(packet),0);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)return 0;
			return errno;
		}
		if(got<28||get16(packet)!=1||get16(packet+2)!=ETH_P_IP||
		   packet[4]!=6||packet[5]!=4)continue;
		if(memcmp(packet+14,&wire,sizeof(wire))||
		   !memcmp(packet+8,c->hardware,6))
			continue;
		*conflict=true;
		return 0;
	}
}

void dhcp_arp_close(dhcp_client*c){
	if(c->arp_socket>=0)close(c->arp_socket);
	c->arp_socket=-1;
}
