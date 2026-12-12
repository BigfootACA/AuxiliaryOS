/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<net/if_arp.h>
#include<net/route.h>

static int procfs_put_padded_line(text_buffer*b,const char*line,size_t width){
	size_t length;
	if(unlikely(!b||!line))RET(EINVAL);
	length=strlen(line);
	return text_printf(
		b,"%s%*s\n",line,(int)(length<width?width-length:0),""
	);
}

int format_ipv4(char*buffer,size_t size,uint32_t address){
	uint32_t host=ntohl(address);
	int len;
	if(unlikely(!buffer||!size))RET(EINVAL);
	len=snprintf(
		buffer,size,"%u.%u.%u.%u",
		(unsigned)((host>>24)&0xff),(unsigned)((host>>16)&0xff),
		(unsigned)((host>>8)&0xff),(unsigned)(host&0xff)
	);
	if(unlikely(len<0||(size_t)len>=size))RET(EOVERFLOW);
	return 0;
}

int format_ipv6(char*buffer,size_t size,const struct in6_addr*address){
	uint16_t words[8];
	int best_start=-1,best_length=0,current_start=-1,current_length=0;
	size_t used=0;
	if(unlikely(!buffer||!size||!address))RET(EINVAL);
	for(unsigned i=0;i<ARRAYLEN(words);i++){
		words[i]=(uint16_t)(((uint16_t)address->s6_addr[i*2]<<8)|address->s6_addr[i*2+1]);
		if(!words[i]){
			if(current_start<0)current_start=(int)i,current_length=0;
			current_length++;
			if(current_length>best_length)best_start=current_start,best_length=current_length;
		}else current_start=-1,current_length=0;
	}
	if(best_length<2)best_start=-1,best_length=0;
	for(int i=0;i<8;){
		int length;
		if(i==best_start){
			if(unlikely(size-used<3))RET(EOVERFLOW);
			buffer[used++]=':',buffer[used++]=':';
			i+=best_length;
			continue;
		}
		if(i&&i!=best_start+best_length){
			if(unlikely(size-used<2))RET(EOVERFLOW);
			buffer[used++]=':';
		}
		length=snprintf(buffer+used,size-used,"%x",(unsigned)words[i++]);
		if(unlikely(length<0||(size_t)length>=size-used))RET(EOVERFLOW);
		used+=(size_t)length;
	}
	if(unlikely(used>=size))RET(EOVERFLOW);
	buffer[used]=0;
	return 0;
}

static int netdev_records_get(net_device_info**out,size_t*count){
	net_device_info*devices=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		r=netdev_snapshot(NULL,0,NULL,&initial);
		if(unlikely(r!=0))return r;
		if(unlikely(initial>SIZE_MAX/sizeof(*devices)))RET(EOVERFLOW);
		if(initial){
			devices=malloc(initial*sizeof(*devices));
			if(unlikely(!devices))RET(ENOMEM);
		}
		r=netdev_snapshot(devices,initial,&written,&total);
		if(unlikely(r!=0)){
			free(devices);
			return r;
		}
		if(total<=initial){
			*out=devices,*count=written;
			return 0;
		}
		free(devices),devices=NULL;
	}
	RET(EAGAIN);
}

int build_net_dev(text_buffer*b){
	net_device_info*devices=NULL;
	size_t count=0;
	int r=netdev_records_get(&devices,&count);
	if(unlikely(r!=0))return r;
	r=text_puts(
		b,
		"Inter-|   Receive                                                |  Transmit\n"
		" face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
	);
	if(unlikely(r!=0)){
		free(devices);
		return r;
	}
	for(size_t i=0;i<count;i++){
		net_device_info*d=&devices[i];
		r=text_printf(
			b,"%6s: %7llu %7llu %4llu %4llu %4llu %5llu %10llu %9llu %8llu %7llu %4llu %4llu %4llu %5llu %7llu %10llu\n",d->name,
			(unsigned long long)d->stats.rx_bytes,(unsigned long long)d->stats.rx_packets,
			(unsigned long long)d->stats.rx_errors,
			(unsigned long long)(d->stats.rx_dropped+d->stats.rx_missed_errors),
			(unsigned long long)d->stats.rx_fifo_errors,
			(unsigned long long)(d->stats.rx_length_errors+d->stats.rx_over_errors+
				d->stats.rx_crc_errors+d->stats.rx_frame_errors),
			(unsigned long long)d->stats.rx_compressed,
			(unsigned long long)d->stats.multicast,
			(unsigned long long)d->stats.tx_bytes,(unsigned long long)d->stats.tx_packets,
			(unsigned long long)d->stats.tx_errors,(unsigned long long)d->stats.tx_dropped,
			(unsigned long long)d->stats.tx_fifo_errors,
			(unsigned long long)d->stats.collisions,
			(unsigned long long)(d->stats.tx_carrier_errors+
				d->stats.tx_aborted_errors+d->stats.tx_window_errors+
				d->stats.tx_heartbeat_errors),
			(unsigned long long)d->stats.tx_compressed
		);
		if(unlikely(r!=0)){
			free(devices);
			return r;
		}
	}
	free(devices);
	return 0;
}

int build_net_route(text_buffer*b){
	ipv4_route_info*routes;
	size_t used=0,total=0;
	int result;
	routes=calloc(IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,sizeof(*routes));
	if(unlikely(!routes))RET(ENOMEM);
	result=text_printf(
		b,"%-127s\n",
		"Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT"
	);
	if(unlikely(result!=0)){
		free(routes);
		return result;
	}
	if(ipv4_route_snapshot(routes,IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,&used,&total)!=0){
		free(routes);
		RET(EIO);
	}
	for(size_t i=0;i<used;i++){
		ipv4_route_info*r=&routes[i];
		char line[256];
		unsigned flags=RTF_UP;
		if(r->gateway)flags|=RTF_GATEWAY;
		if(r->netmask==htonl(UINT32_MAX))flags|=RTF_HOST;
		if(r->flags&RTF_REJECT)flags|=RTF_REJECT;
		int length=snprintf(
			line,sizeof(line),
			"%s\t%08X\t%08X\t%04X\t0\t0\t%u\t%08X\t0\t0\t0",
			r->name,(unsigned)r->destination,(unsigned)r->gateway,
			flags,(unsigned)r->metric,(unsigned)r->netmask
		);
		if(unlikely(length<0||(size_t)length>=sizeof(line))){
			free(routes);
			RET(EOVERFLOW);
		}
		result=procfs_put_padded_line(b,line,127);
		if(unlikely(result!=0)){
			free(routes);
			return result;
		}
	}
	free(routes);
	return 0;
}

static int format_ipv6_hex(char buffer[33],const struct in6_addr*address){
	static const char digits[]="0123456789abcdef";
	if(unlikely(!buffer||!address))RET(EINVAL);
	for(size_t i=0;i<sizeof(address->s6_addr);i++){
		buffer[i*2]=digits[address->s6_addr[i]>>4];
		buffer[i*2+1]=digits[address->s6_addr[i]&0x0f];
	}
	buffer[32]=0;
	return 0;
}

static uint8_t proc_ipv6_address_scope(const struct in6_addr*address){
	if(IN6_IS_ADDR_LOOPBACK(address))return LINUX_RT_SCOPE_HOST;
	if(IN6_IS_ADDR_LINKLOCAL(address))return LINUX_RT_SCOPE_LINK;
	if(IN6_IS_ADDR_SITELOCAL(address))return LINUX_RT_SCOPE_SITE;
	return 0;
}

static uint8_t proc_ipv6_address_flags(uint32_t flags){
	uint8_t result=0;
	if(flags&IPV6_ADDRESS_F_DADFAILED)result|=LINUX_IFA_F_DADFAILED;
	if(flags&IPV6_ADDRESS_F_DEPRECATED)result|=LINUX_IFA_F_DEPRECATED;
	if(flags&IPV6_ADDRESS_F_TENTATIVE)result|=LINUX_IFA_F_TENTATIVE;
	if(flags&IPV6_ADDRESS_F_PERMANENT)result|=LINUX_IFA_F_PERMANENT;
	return result;
}

int build_net_if_inet6(text_buffer*b){
	ipv6_address_info*addresses;
	size_t written=0,total=0;
	int r;
	addresses=calloc(IPV6_ADDRESS_MAX,sizeof(*addresses));
	if(unlikely(!addresses))RET(ENOMEM);
	r=ipv6_address_snapshot(addresses,IPV6_ADDRESS_MAX,&written,&total);
	if(unlikely(r!=0)){
		free(addresses);
		return r;
	}
	for(size_t i=0;i<written;i++){
		char address[33];
		ipv6_address_info*info=&addresses[i];
		if(unlikely((r=format_ipv6_hex(address,&info->address))!=0))break;
		r=text_printf(
			b,"%s %02x %02x %02x %02x %8s\n",address,(unsigned)info->ifindex,
			(unsigned)info->prefix_length,(unsigned)proc_ipv6_address_scope(&info->address),
			(unsigned)proc_ipv6_address_flags(info->flags),info->name
		);
		if(unlikely(r!=0))break;
	}
	free(addresses);
	return r;
}

int build_net_ipv6_route(text_buffer*b){
	ipv6_route_info*routes;
	size_t written=0,total=0;
	int r;
	routes=calloc(IPV6_ROUTE_MAX+IPV6_ADDRESS_MAX,sizeof(*routes));
	if(unlikely(!routes))RET(ENOMEM);
	r=ipv6_route_snapshot(routes,IPV6_ROUTE_MAX+IPV6_ADDRESS_MAX,&written,&total);
	if(unlikely(r!=0)){
		free(routes);
		return r;
	}
	for(size_t i=0;i<written;i++){
		char destination[33],gateway[33];
		ipv6_route_info*info=&routes[i];
		if(unlikely((r=format_ipv6_hex(destination,&info->destination))!=0))break;
		if(unlikely((r=format_ipv6_hex(gateway,&info->gateway))!=0))break;
		r=text_printf(
			b,"%s %02x 00000000000000000000000000000000 00 %s %08x %08x %08x %08x %8s\n",
			destination,(unsigned)info->prefix_length,gateway,
			(unsigned)info->metric,(unsigned)info->refcount,0U,
			(unsigned)info->flags,info->name
		);
		if(unlikely(r!=0))break;
	}
	free(routes);
	return r;
}

int build_net_arp(text_buffer*b){
	ipv4_arp_info*entries;
	size_t used=0,total=0;
	char address[16];
	int r;
	entries=calloc(IPV4_ARP_MAX,sizeof(*entries));
	if(unlikely(!entries))RET(ENOMEM);
	r=text_puts(b,"IP address       HW type     Flags       HW address            Mask     Device\n");
	if(unlikely(r!=0)){
		free(entries);
		return r;
	}
	if(ipv4_arp_snapshot(entries,IPV4_ARP_MAX,&used,&total)!=0){
		free(entries);
		RET(EIO);
	}
	for(size_t i=0;i<used;i++){
		ipv4_arp_info*e=&entries[i];
		r=format_ipv4(address,sizeof(address),e->address);
		if(unlikely(r!=0))break;
		{
			unsigned flags=e->flags&ATF_PERM?ATF_PERM|ATF_COM:
				e->flags&ATF_COM?ATF_COM:0;
			r=text_printf(
				b,"%-16s 0x%-10x0x%-10x%02x:%02x:%02x:%02x:%02x:%02x     *        %s\n",
				address,(unsigned)e->hardware_type,flags,e->hardware[0],e->hardware[1],
				e->hardware[2],e->hardware[3],e->hardware[4],e->hardware[5],e->name
			);
		}
		if(unlikely(r!=0))break;
	}
	free(entries);
	return r;
}
