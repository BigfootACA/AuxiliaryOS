/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"

static int tcp_records_get(sa_family_t family,tcp_socket_info**out,size_t*count){
	tcp_socket_info*records=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(tcp_socket_snapshot(family,NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=malloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=tcp_socket_snapshot(family,records,initial,&written,&total);
		if(unlikely(r!=0)){
			free(records);
			return r;
		}
		if(total<=initial){
			*out=records,*count=written;
			return 0;
		}
		/* Keep the captured prefix if the table grows on every retry. */
		if(attempt==3){
			*out=records,*count=written;
			return 0;
		}
		free(records),records=NULL;
	}
	return 0;
}

static int udp_records_get(sa_family_t family,udp_socket_info**out,size_t*count){
	udp_socket_info*records=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(udp_socket_snapshot(family,NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=malloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=udp_socket_snapshot(family,records,initial,&written,&total);
		if(unlikely(r!=0)){
			free(records);
			return r;
		}
		if(total<=initial){
			*out=records,*count=written;
			return 0;
		}
		/* Keep the captured prefix if the table grows on every retry. */
		if(attempt==3){
			*out=records,*count=written;
			return 0;
		}
		free(records),records=NULL;
	}
	return 0;
}

static uint64_t proc_timer_remaining_ticks(uint64_t expires,uint64_t now){
	uint64_t milliseconds=expires>now?expires-now:0;
	/* /proc/net exposes clock_t units; Linux USER_HZ is 100 on ARM. */
	return milliseconds/10+(milliseconds%10!=0);
}

static int format_proc_inet_address(char*buffer,size_t size,const inet_address*address,sa_family_t family){
	int length;
	if(unlikely(!buffer||!size||!address||address->family!=family))RET(EINVAL);
	if(family==AF_INET)length=snprintf(buffer,size,"%08X",(unsigned)address->addr.v4);
	else if(family==AF_INET6){
		uint32_t words[4];
		memcpy(words,address->addr.v6,sizeof(words));
		length=snprintf(
			buffer,size,"%08X%08X%08X%08X",
			(unsigned)words[0],(unsigned)words[1],(unsigned)words[2],(unsigned)words[3]
		);
	}else RET(EAFNOSUPPORT);
	if(unlikely(length<0||(size_t)length>=size))RET(EOVERFLOW);
	return 0;
}

int build_net_tcp_family(text_buffer*b,sa_family_t family){
	tcp_socket_info*records=NULL;
	size_t count=0;
	uint64_t now=timer_read_milliseconds();
	int r=tcp_records_get(family,&records,&count);
	if(unlikely(r!=0))return r;
	r=text_puts(
		b,
		family==AF_INET6?
		"  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n":
		"  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
	);
	for(size_t i=0;r==0&&i<count;i++){
		tcp_socket_info*info=&records[i];
		char local[33],remote[33];
		r=format_proc_inet_address(local,sizeof(local),&info->flow.local.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_inet_address(remote,sizeof(remote),&info->flow.remote.address,family);
		if(unlikely(r!=0))break;
		r=text_printf(
			b,
			"%4zu: %s:%04X %s:%04X %02X %08llX:%08llX %02X:%08llX %08X %5u %8u %llu 1 0000000000000000 100 0 0 10 0\n",
			i,local,(unsigned)ntohs(info->flow.local.port),remote,
			(unsigned)ntohs(info->flow.remote.port),(unsigned)info->state,
			(unsigned long long)info->transmit_queue,(unsigned long long)info->receive_queue,
			(unsigned)info->timer_active,
			(unsigned long long)proc_timer_remaining_ticks(info->timer_expires_ms,now),
			(unsigned)info->retransmits,0U,0U,(unsigned long long)info->inode
		);
	}
	free(records);
	return r;
}

int build_net_udp_family(text_buffer*b,sa_family_t family){
	udp_socket_info*records=NULL;
	size_t count=0;
	int r=udp_records_get(family,&records,&count);
	if(unlikely(r!=0))return r;
	r=text_puts(
		b,
		family==AF_INET6?
		"  sl  local_address                         remote_address                        "
		"st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n":
		"   sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n"
	);
	for(size_t i=0;r==0&&i<count;i++){
		udp_socket_info*info=&records[i];
		char local[33],remote[33];
		r=format_proc_inet_address(local,sizeof(local),&info->flow.local.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_inet_address(remote,sizeof(remote),&info->flow.remote.address,family);
		if(unlikely(r!=0))break;
		r=text_printf(
			b,
			"%4zu: %s:%04X %s:%04X %02X %08llX:%08llX 00:00000000 00000000 %5u %8u %llu 2 0000000000000000 0\n",
			i,local,(unsigned)ntohs(info->flow.local.port),remote,
			(unsigned)ntohs(info->flow.remote.port),(unsigned)info->state,
			(unsigned long long)info->transmit_queue,(unsigned long long)info->receive_queue,
			0U,0U,(unsigned long long)info->inode
		);
	}
	free(records);
	return r;
}

int build_net_dns(text_buffer*b){
	ipv4_dns_info*records=NULL;
	ipv6_dns_info*records6=NULL;
	size_t initial=0,written=0,total=0;
	int r;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(ipv4_dns_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=malloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=ipv4_dns_snapshot(records,initial,&written,&total);
		if(unlikely(r!=0)){
			free(records);
			return r;
		}
		if(total<=initial)break;
		free(records),records=NULL;
		if(attempt==3)RET(EAGAIN);
	}
	for(size_t i=0;i<written;i++){
		char address[INET_ADDRSTRLEN];
		r=format_ipv4(address,sizeof(address),records[i].address);
		if(unlikely(r!=0))break;
		r=text_printf(b,"nameserver %s\n",address);
		if(unlikely(r!=0))break;
	}
	free(records);
	if(unlikely(r!=0))return r;
	initial=written=total=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(ipv6_dns_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records6)))RET(EOVERFLOW);
		if(initial){
			records6=malloc(initial*sizeof(*records6));
			if(unlikely(!records6))RET(ENOMEM);
		}
		r=ipv6_dns_snapshot(records6,initial,&written,&total);
		if(unlikely(r!=0)){
			free(records6);
			return r;
		}
		if(total<=initial)break;
		free(records6),records6=NULL;
		if(attempt==3)RET(EAGAIN);
	}
	for(size_t i=0;i<written;i++){
		char address[INET6_ADDRSTRLEN];
		r=format_ipv6(address,sizeof(address),&records6[i].server);
		if(unlikely(r!=0))break;
		if(IN6_IS_ADDR_LINKLOCAL(&records6[i].server)){
			if(records6[i].name[0])r=text_printf(b,"nameserver %s%%%s\n",address,records6[i].name);
			else r=text_printf(b,"nameserver %s%%%u\n",address,records6[i].ifindex);
		}else r=text_printf(b,"nameserver %s\n",address);
		if(unlikely(r!=0))break;
	}
	free(records6);
	return r;
}
