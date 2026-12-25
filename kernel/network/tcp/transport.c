#include "tcp-private.h"

static int tcp_transport_error(
	const inet_flow*flow,const inet_transport_error_info*info
){
	tcp_endpoint*endpoint;
	struct tcphdr header;
	size_t network_header,transport_mtu,path_mss;
	uint32_t sequence=0;
	bool have_sequence=false,wake_timer=false;
	if(unlikely(!flow||!info))RET(EINVAL);
	if(info->error!=EMSGSIZE){
		if (info->payload && info->length >= sizeof(header)) {
			memcpy(&header, info->payload, sizeof(header));
			sequence = ntohl(header.seq);
			have_sequence = true;
		}
		if(!(endpoint=tcp_lookup_exact(flow,info->ifindex)))return 0;
		spinlock_lock(&endpoint->lock);
		if(endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV){
			if (!have_sequence ||
			    (endpoint->state == TCP_SYN_SENT &&
			     sequence != endpoint->iss) ||
			    !tcp_seq_between(sequence, endpoint->snd_una,
					     tcp_sent_sequence_locked(endpoint)))
				goto unlock;
			tcp_owner_error_locked(endpoint,info->error);
			tcp_wake_all_locked(endpoint);
		}
		spinlock_unlock(&endpoint->lock);
		tcp_endpoint_put(endpoint);
		return 0;
	}
	if(info->error!=EMSGSIZE||!info->path_mtu)return 0;
	network_header=flow->local.address.family==AF_INET6?40U:20U;
	if(info->path_mtu<=network_header+TCP_HEADER_MIN)return 0;
	transport_mtu=info->path_mtu-network_header;
	path_mss=transport_mtu-TCP_HEADER_MIN;
	if (path_mss < TCP_RECEIVE_MSS_MIN)
		return 0;
	if(info->payload&&info->length>=sizeof(header)){
		memcpy(&header,info->payload,sizeof(header));
		sequence=ntohl(header.seq);
		have_sequence=true;
	}
	if(!(endpoint=tcp_lookup_exact(flow,info->ifindex)))return 0;
	spinlock_lock(&endpoint->lock);
	if(have_sequence&&!tcp_seq_between(
		sequence,endpoint->snd_una,tcp_sent_sequence_locked(endpoint)
	))goto unlock;
	if(path_mss>=endpoint->path_mss)goto unlock;
	endpoint->path_mss=path_mss;
	endpoint->local_mss=endpoint->user_mss?
		MIN(endpoint->user_mss,path_mss):path_mss;
	if(endpoint->retransmit.head){
		container_val(oldest,endpoint->retransmit.head,tcp_tx_segment,node);
		if(oldest->length>transport_mtu){
			oldest->deadline=timer_read_milliseconds();
			wake_timer=true;
		}
	}
	wait_queue_wake_all(&endpoint->write_wait);
	unlock:
	spinlock_unlock(&endpoint->lock);
	if(wake_timer)wait_queue_wake(&tcp_timer_wait);
	tcp_endpoint_put(endpoint);
	return 0;
}

static inet_transport_protocol tcp_protocol={
	.type=SOCK_STREAM,
	.protocol=IPPROTO_TCP,
	.default_protocol=true,
	.create=tcp_socket_create,
	.receive=tcp_receive,
	.error=tcp_transport_error,
};

static void tcp_init(void){
	int r=inet_transport_register(&tcp_protocol);
	if(r&&r!=EEXIST){
		log_warn("register TCP transport failed: %s",strerror(r));
		return;
	}
	if(!(tcp_timer_task=task_create_kernel_ex(
		"tcp-timer",tcp_timer_worker,NULL,TASK_PRIORITY_DEFAULT,false
	))){
		log_warn("create TCP timer failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(tcp_timer_task))!=0){
		log_warn("start TCP timer failed: %s",strerror(r));
		task_free(tcp_timer_task);
		tcp_timer_task=NULL;
	}
}
KERNEL_CONSTRUCTOR(tcp_init);
