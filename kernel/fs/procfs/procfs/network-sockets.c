/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<netinet/tcp.h>

static int procfs_put_padded_line(text_buffer*b,const char*line,size_t width){
	size_t length;
	if(unlikely(!b||!line))RET(EINVAL);
	length=strlen(line);
	return text_printf(
		b,"%s%*s\n",line,(int)(length<width?width-length:0),""
	);
}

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

static int format_proc_pointer(char*buffer,size_t size,uintptr_t pointer){
	uintptr_t visible=0;
	task*current=task_current();
	int width=(int)(sizeof(uintptr_t)*2),length;
	if(current&&task_capable(current,NS_CAP_SYSLOG)&&
		current->euid==current->uid&&current->egid==current->gid)
		visible=pointer;
	length=snprintf(buffer,size,"%0*llx",width,(unsigned long long)visible);
	if(unlikely(length<0||(size_t)length>=size))RET(EOVERFLOW);
	return 0;
}

int build_net_tcp_family(text_buffer*b,sa_family_t family){
	tcp_socket_info*records=NULL;
	size_t count=0;
	uint64_t now=timer_read_milliseconds();
	int r=tcp_records_get(family,&records,&count);
	if(unlikely(r!=0))return r;
	{
		const char*header=family==AF_INET6?
			"  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode":
			"  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode";
		r=family==AF_INET?procfs_put_padded_line(b,header,149):text_printf(b,"%s\n",header);
	}
	for(size_t i=0;r==0&&i<count;i++){
		tcp_socket_info*info=&records[i];
		char local[33],remote[33],pointer[sizeof(uintptr_t)*2+1];
		char line[320];
		bool transient=info->state==TCP_TIME_WAIT||info->state==TCP_SYN_RECV;
		r=format_proc_inet_address(local,sizeof(local),&info->flow.local.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_inet_address(remote,sizeof(remote),&info->flow.remote.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_pointer(pointer,sizeof(pointer),info->pointer);
		if(unlikely(r!=0))break;
		{
			int length;
			if(transient)length=snprintf(
				line,sizeof(line),
				"%4zu: %s:%04X %s:%04X %02X %08llX:%08llX %02X:%08llX %08X %5u %8u %llu %u %s",
				i,local,(unsigned)ntohs(info->flow.local.port),remote,
				(unsigned)ntohs(info->flow.remote.port),(unsigned)info->state,
				(unsigned long long)info->transmit_queue,(unsigned long long)info->receive_queue,
				(unsigned)info->timer_active,
				(unsigned long long)proc_timer_remaining_ticks(info->timer_expires_ms,now),
				(unsigned)info->retransmits,(unsigned)info->uid,(unsigned)info->timeout,
				(unsigned long long)info->inode,
				info->state==TCP_SYN_RECV?0:info->refcount,pointer
			);
			else length=snprintf(
				line,sizeof(line),
				"%4zu: %s:%04X %s:%04X %02X %08llX:%08llX %02X:%08llX %08X %5u %8u %llu %u %s %u %u %u %u %lld",
				i,local,(unsigned)ntohs(info->flow.local.port),remote,
				(unsigned)ntohs(info->flow.remote.port),(unsigned)info->state,
				(unsigned long long)info->transmit_queue,(unsigned long long)info->receive_queue,
				(unsigned)info->timer_active,
				(unsigned long long)proc_timer_remaining_ticks(info->timer_expires_ms,now),
				(unsigned)info->retransmits,(unsigned)info->uid,(unsigned)info->timeout,
				(unsigned long long)info->inode,info->refcount,pointer,
				info->rto,info->ack_timeout,info->quickack,info->congestion_window,
				(long long)info->slow_start_threshold
			);
			if(unlikely(length<0||(size_t)length>=sizeof(line))){r=EOVERFLOW;break;}
			r=family==AF_INET?procfs_put_padded_line(b,line,149):text_printf(b,"%s\n",line);
		}
	}
	free(records);
	return r;
}
int build_net_udp_family(text_buffer*b,sa_family_t family){
	udp_socket_info*records=NULL;
	size_t count=0;
	int r=udp_records_get(family,&records,&count);
	if(unlikely(r!=0))return r;
	{
		const char*header=family==AF_INET6?
			"  sl  local_address                         remote_address                        "
			"st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops":
			"   sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops";
		r=family==AF_INET?procfs_put_padded_line(b,header,127):text_printf(b,"%s\n",header);
	}
	for(size_t i=0;r==0&&i<count;i++){
		udp_socket_info*info=&records[i];
		char local[33],remote[33],pointer[sizeof(uintptr_t)*2+1];
		char line[256];
		r=format_proc_inet_address(local,sizeof(local),&info->flow.local.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_inet_address(remote,sizeof(remote),&info->flow.remote.address,family);
		if(unlikely(r!=0))break;
		r=format_proc_pointer(pointer,sizeof(pointer),info->pointer);
		if(unlikely(r!=0))break;
		{
			int length=snprintf(
				line,sizeof(line),
				"%5u: %s:%04X %s:%04X %02X %08llX:%08llX 00:00000000 00000000 %5u %8u %llu %u %s %u",
			info->bucket,local,(unsigned)ntohs(info->flow.local.port),remote,
			(unsigned)ntohs(info->flow.remote.port),(unsigned)info->state,
			(unsigned long long)info->transmit_queue,(unsigned long long)info->receive_queue,
			(unsigned)info->uid,0U,(unsigned long long)info->inode,
			info->refcount,pointer,info->drops
			);
			if(unlikely(length<0||(size_t)length>=sizeof(line))){r=EOVERFLOW;break;}
			r=family==AF_INET?procfs_put_padded_line(b,line,127):text_printf(b,"%s\n",line);
		}
	}
	free(records);
	return r;
}
