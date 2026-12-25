#include "tcp-private.h"
#include<kernel/net/masquerade.h>
#include<kernel/net/random.h>

static uint64_t tcp_next_bind_id;

bool tcp_binding_overlap(
	const inet_address*first,bool first_v6_only,
	const inet_address*second,bool second_v6_only
){
	inet_address first_native,second_native;
	bool overlap;
	overlap=tcp_binding_ipv4_address(first,first_v6_only,&first_native);
	overlap=overlap&&tcp_binding_ipv4_address(second,second_v6_only,&second_native);
	overlap=overlap&&tcp_address_overlap(&first_native,&second_native);
	if(overlap)return true;
	overlap=tcp_binding_ipv6_address(first,&first_native);
	overlap=overlap&&tcp_binding_ipv6_address(second,&second_native);
	return overlap&&tcp_address_overlap(&first_native,&second_native);
}

bool tcp_binding_wire_address(
	const tcp_endpoint*endpoint,sa_family_t family,inet_address*address
){
	if(!endpoint||!address)return false;
	if(family==AF_INET)return tcp_binding_ipv4_address(
		&endpoint->bind_address,endpoint->v6_only,address
	);
	if(family==AF_INET6)return tcp_binding_ipv6_address(
		&endpoint->bind_address,address
	);
	return false;
}

/* Convert an AF_INET6 socket's mapped peer tuple into its IPv4 wire tuple. */
int tcp_flow_normalize_locked(
	const tcp_endpoint*endpoint,inet_flow*flow
){
	uint32_t value;
	if(unlikely(!endpoint||!flow))return EINVAL;
	if(flow->remote.address.family==AF_INET6&&inet_address_is_ipv4_mapped(&flow->remote.address,&value)){
		if(endpoint->v6_only)return ENETUNREACH;
		inet_address_set_ipv4(&flow->remote.address,value);
		flow->remote.flowinfo=0;
		flow->remote.ifindex=0;
	}
	if(flow->remote.address.family!=AF_INET)return 0;
	if(endpoint->family!=AF_INET6)return
		flow->local.address.family==AF_INET?0:EAFNOSUPPORT;
	if(endpoint->v6_only)return ENETUNREACH;
	if(flow->local.address.family==AF_UNSPEC||inet_address_is_any(&flow->local.address)){
		inet_address_set_ipv4(&flow->local.address,0);
		return 0;
	}
	if(flow->local.address.family==AF_INET)return 0;
	if(!inet_address_is_ipv4_mapped(&flow->local.address,&value))
		return EAFNOSUPPORT;
	inet_address_set_ipv4(&flow->local.address,value);
	return 0;
}

uint32_t tcp_flow_hash(const inet_flow*flow,uint32_t ifindex){
	uint32_t hash=UINT32_C(2166136261);
	const uint8_t*bytes;
	size_t length;
	if(!flow)return 0;
	hash=(hash^(uint8_t)(flow->local.port>>8))*UINT32_C(16777619);
	hash=(hash^(uint8_t)flow->local.port)*UINT32_C(16777619);
	hash=(hash^(uint8_t)(flow->remote.port>>8))*UINT32_C(16777619);
	hash=(hash^(uint8_t)flow->remote.port)*UINT32_C(16777619);
	if(flow->local.address.family==AF_INET){
		bytes=(const uint8_t*)&flow->local.address.addr.v4;
		length=sizeof(flow->local.address.addr.v4);
	}else{
		bytes=flow->local.address.addr.v6;
		length=sizeof(flow->local.address.addr.v6);
	}
	for(size_t i=0;i<length;i++)hash=(hash^bytes[i])*UINT32_C(16777619);
	if(flow->remote.address.family==AF_INET){
		bytes=(const uint8_t*)&flow->remote.address.addr.v4;
		length=sizeof(flow->remote.address.addr.v4);
	}else{
		bytes=flow->remote.address.addr.v6;
		length=sizeof(flow->remote.address.addr.v6);
	}
	for(size_t i=0;i<length;i++)hash=(hash^bytes[i])*UINT32_C(16777619);
	for(size_t i=0;i<sizeof(ifindex);i++)
		hash=(hash^((const uint8_t*)&ifindex)[i])*UINT32_C(16777619);
	return hash;
}

tcp_endpoint*tcp_endpoint_get(tcp_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

tcp_tx_segment*tcp_tx_get(tcp_tx_segment*segment){
	if(segment)atomic_inc(&segment->refs);
	return segment;
}

void tcp_tx_put(tcp_tx_segment*segment){
	if(segment&&atomic_dec_and_test(&segment->refs))free(segment);
}

void tcp_rx_free(tcp_rx_chunk*chunk){
	free(chunk);
}

void tcp_endpoint_put(tcp_endpoint*endpoint){
	list*node;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(chunk,node,tcp_rx_chunk,node);
		tcp_rx_free(chunk);
	}
	while((node=list_queue_pop(&endpoint->out_of_order))){
		container_val(chunk,node,tcp_rx_chunk,node);
		tcp_rx_free(chunk);
	}
	while((node=list_queue_pop(&endpoint->retransmit))){
		container_val(segment,node,tcp_tx_segment,node);
		tcp_tx_put(segment);
	}
	WARN_ON(!list_queue_empty(&endpoint->syn_queue));
	WARN_ON(!list_queue_empty(&endpoint->accept_queue));
	WARN_ON(endpoint->listener!=NULL);
	free(endpoint);
}

tcp_endpoint*tcp_endpoint_new(socket*owner,sa_family_t family){
	tcp_endpoint*endpoint;
	uint64_t now;
	if(unlikely(family<=AF_UNSPEC||family>=AF_MAX))EPRET(EAFNOSUPPORT);
	endpoint=zalloc(sizeof(*endpoint));
	if(unlikely(!endpoint))return NULL;
	now=timer_read_milliseconds();
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->state_lock,"tcp-state");
	mutex_init(&endpoint->receive_lock,"tcp-receive");
	mutex_init(&endpoint->send_lock,"tcp-send");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("tcp-read");
	endpoint->write_wait=(wait_queue)wait_queue_initiator("tcp-write");
	endpoint->accept_wait=(wait_queue)wait_queue_initiator("tcp-accept");
	endpoint->state_wait=(wait_queue)wait_queue_initiator("tcp-state");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->out_of_order=(list_queue)list_queue_initiator;
	endpoint->retransmit=(list_queue)list_queue_initiator;
	endpoint->syn_queue=(list_queue)list_queue_initiator;
	endpoint->accept_queue=(list_queue)list_queue_initiator;
	endpoint->owner=owner;
	endpoint->creator_uid=owner?owner->creator_uid:0;
	endpoint->bind_id=__atomic_add_fetch(&tcp_next_bind_id,1,__ATOMIC_RELAXED);
	endpoint->family=family;
	endpoint->bind_address.family=family;
	endpoint->flow.local.address=endpoint->bind_address;
	endpoint->receive_limit=TCP_RECEIVE_BUFFER;
	endpoint->send_limit=TCP_SEND_BUFFER;
	endpoint->path_mss=family==AF_INET6?TCP_MSS_DESIRED:TCP_MSS_DEFAULT;
	endpoint->local_mss=endpoint->path_mss;
	endpoint->peer_mss=endpoint->local_mss;
	tcp_receive_mss_reset_locked(endpoint);
	tcp_receive_rtt_reset_locked(endpoint);
	endpoint->snd_wnd=TCP_MAXWIN;
	endpoint->persist_rto_ms=TCP_PERSIST_MIN_MS;
	endpoint->keepalive_idle=TCP_KEEPIDLE_DEFAULT;
	endpoint->keepalive_interval=TCP_KEEPINTVL_DEFAULT;
	endpoint->keepalive_count=TCP_KEEPCNT_DEFAULT;
	endpoint->keepalive_last_activity_ms=now;
	endpoint->last_data_sent_ms=now;
	endpoint->last_data_received_ms=now;
	endpoint->last_ack_received_ms=now;
	endpoint->syn_retries=TCP_SYN_RETRIES;
	endpoint->rto_ms=TCP_INITIAL_RTO_MS;
	endpoint->rto_max_ms=TCP_RTO_MAX_DEFAULT_MS;
	endpoint->rto_min_ms=TCP_RTO_MIN_DEFAULT_MS;
	endpoint->delack_max_ms=TCP_DELACK_MAX_DEFAULT_MS;
	endpoint->linger2=TCP_FIN_WAIT2_MS/1000U;
	endpoint->quickack=TCP_QUICKACK_INITIAL;
	endpoint->rcv_wscale=tcp_receive_scale_locked(endpoint);
	endpoint->snd_wscale=0;
	endpoint->window_scale_enabled=false;
	tcp_congestion_reset_locked(endpoint);
	/* Linux defaults AF_INET6 stream sockets to dual-stack operation. */
	endpoint->v6_only=false;
	endpoint->hop_limit=family==AF_INET6?64:IPDEFTTL;
	endpoint->pmtudisc=IP_PMTUDISC_WANT;
	endpoint->flow.tos=endpoint->tos;
	endpoint->flow.traffic_class=endpoint->traffic_class;
	endpoint->flow.pmtudisc=endpoint->pmtudisc;
	endpoint->flow.output_options=true;
	endpoint->state=TCP_CLOSE;
	return endpoint;
}

/* endpoint->lock is held by the caller. */
void tcp_owner_state_locked(tcp_endpoint*endpoint,socket_state state){
	socket*owner=endpoint?endpoint->owner:NULL;
	if(!owner)return;
	spinlock_lock(&owner->lock);
	owner->state=state;
	spinlock_unlock(&owner->lock);
}

/* endpoint->lock is held by the caller. */
void tcp_owner_error_locked(tcp_endpoint*endpoint,int error){
	socket*owner=endpoint?endpoint->owner:NULL;
	endpoint->error=error;
	if(!owner)return;
	spinlock_lock(&owner->lock);
	owner->error=error;
	spinlock_unlock(&owner->lock);
}

/* endpoint->lock is held; socket SO_ERROR and I/O consume one shared error. */
int tcp_take_error_locked(tcp_endpoint*endpoint){
	socket*owner=endpoint?endpoint->owner:NULL;
	int error=endpoint?endpoint->error:0;
	if(!error)return 0;
	if(owner){
		spinlock_lock(&owner->lock);
		if(!owner->error)error=0;
		else owner->error=0;
		spinlock_unlock(&owner->lock);
	}
	endpoint->error=0;
	return error;
}

/* endpoint->lock is held by the caller. */
void tcp_wake_all_locked(tcp_endpoint*endpoint){
	wait_queue_wake_all(&endpoint->read_wait);
	wait_queue_wake_all(&endpoint->write_wait);
	wait_queue_wake_all(&endpoint->accept_wait);
	wait_queue_wake_all(&endpoint->state_wait);
}

bool tcp_table_detach_locked(tcp_endpoint*endpoint){
	tcp_endpoint**at;
	if(!endpoint||!endpoint->registered)return false;
	for(
		at=&tcp_table[tcp_port_hash(endpoint->flow.local.port)];
		*at&&*at!=endpoint;
		at=&(*at)->table_next
	);
	if(WARN_ON(!*at))return false;
	*at=endpoint->table_next;
	endpoint->table_next=NULL;
	endpoint->registered=false;
	return true;
}

/* tcp_table_lock and endpoint->lock are held by the caller. */
void tcp_table_insert_locked(tcp_endpoint*endpoint){
	if(endpoint->registered)return;
	endpoint->table_next=tcp_table[tcp_port_hash(endpoint->flow.local.port)];
	tcp_table[tcp_port_hash(endpoint->flow.local.port)]=endpoint;
	endpoint->registered=true;
	tcp_endpoint_get(endpoint);
}

void tcp_table_remove(tcp_endpoint*endpoint){
	bool detached;
	if(!endpoint)return;
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	detached=tcp_table_detach_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	if(detached)tcp_endpoint_put(endpoint);
}

bool tcp_port_in_use_locked(in_port_t port){
	tcp_endpoint*other;
	for(other=tcp_table[tcp_port_hash(port)];other;other=other->table_next)
		if(other->flow.local.port==port)return true;
	return false;
}

bool tcp_bind_conflict_locked(
	const tcp_endpoint*endpoint,const inet_address*address,in_port_t port,
	uint32_t ifindex,bool allow_reuse
){
	tcp_endpoint*other;
	inet_address native;
	if(tcp_binding_ipv4_address(address,endpoint->v6_only,&native)&&
	   ipv4_masquerade_port_reserved(IPPROTO_TCP,port))return true;
	for(other=tcp_table[tcp_port_hash(port)];other;other=other->table_next){
		uint32_t other_ifindex;
		bool conflict=false;
		bool overlaps;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		/* Passive children share their listener's original bind reservation. */
		if(endpoint->state==TCP_LISTEN&&endpoint->bind_id==other->bind_id){
			spinlock_unlock(&other->lock);
			continue;
		}
		overlaps=tcp_binding_overlap(address,endpoint->v6_only,&other->bind_address,other->v6_only);
		uid_t endpoint_uid = endpoint->owner ?
			endpoint->owner->creator_uid:endpoint->creator_uid;
		uid_t other_uid = other->owner ?
			other->owner->creator_uid:other->creator_uid;
		bool reuse_port=endpoint->reuse_port&&other->reuse_port&&
			endpoint_uid == other_uid;
		bool reuse=allow_reuse&&(reuse_port||(endpoint->reuse_address&&
			other->reuse_address&&other->state!=TCP_LISTEN));
		if(
			tcp_endpoint_ifindex_locked(other,&other_ifindex)==0&&other->bound&&!other->closed&&other->flow.local.port==port&&overlaps&&
			(!ifindex||!other_ifindex||ifindex==other_ifindex)&&!reuse
		)conflict=true;
		spinlock_unlock(&other->lock);
		if(conflict)return true;
	}
	return false;
}

/* tcp_table_lock and endpoint->lock are held by the caller. */
int tcp_bind_port_locked(
	tcp_endpoint*endpoint,const inet_address*address,in_port_t requested,
	uint32_t ifindex,bool allow_reuse
){
	in_port_t port=requested;
	unsigned attempts=1;
	uint16_t candidate = 0;
	if(unlikely(endpoint->bound))RET(EINVAL);
	if(!port){
		attempts=TCP_EPHEMERAL_LAST-TCP_EPHEMERAL_FIRST+1U;
		candidate = net_random_range(TCP_EPHEMERAL_FIRST,
					     TCP_EPHEMERAL_LAST);
#ifdef CONFIG_FULL_SELFTEST
		if(endpoint->test_ephemeral_first)candidate=endpoint->test_ephemeral_first;
		if(endpoint->test_ephemeral_attempts)attempts=endpoint->test_ephemeral_attempts;
#endif
	}
	while(attempts--){
		if (!port)
			port = htons(candidate);
		if(!tcp_bind_conflict_locked(endpoint,address,port,ifindex,allow_reuse&&requested))break;
		if(requested)RET(EADDRINUSE);
		port=0;
		if (candidate == TCP_EPHEMERAL_LAST)
			candidate = TCP_EPHEMERAL_FIRST;
		else
			candidate++;
	}
	if(!port)RET(EADDRINUSE);
	endpoint->bind_address=*address;
	endpoint->flow.local.address=*address;
	endpoint->flow.local.port=port;
	endpoint->flow.local.ifindex=ifindex;
	endpoint->bound_ifindex=ifindex;
	endpoint->bound=true;
	tcp_table_insert_locked(endpoint);
	return 0;
}

int tcp_autobind(tcp_endpoint*endpoint,uint32_t ifindex){
	uint32_t effective;
	int r=0;
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if((r=tcp_ifindex_merge(
		ifindex,endpoint->bound_ifindex,&effective
	))==0&&!endpoint->bound)r=tcp_bind_port_locked(
		endpoint,&endpoint->bind_address,0,effective,true
	);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	if(r)return SETERR(r);
	return 0;
}

struct tcp_isn_input {
	uint8_t family;
	uint8_t local_address[16];
	uint8_t remote_address[16];
	uint16_t local_port;
	uint16_t remote_port;
	uint64_t time_ms;
	uint32_t nonce;
};

static void tcp_isn_material(const inet_flow *flow, uint64_t now,
			     uint32_t nonce, struct tcp_isn_input *input)
{
	memzero(input, sizeof(*input));
	if (!flow)
		return;
	input->family = flow->local.address.family;
	input->local_port = flow->local.port;
	input->remote_port = flow->remote.port;
	if (flow->local.address.family == AF_INET) {
		memcpy(input->local_address, &flow->local.address.addr.v4, 4);
		memcpy(input->remote_address, &flow->remote.address.addr.v4, 4);
	} else if (flow->local.address.family == AF_INET6) {
		memcpy(input->local_address, flow->local.address.addr.v6, 16);
		memcpy(input->remote_address, flow->remote.address.addr.v6, 16);
	}
	input->time_ms = now;
	input->nonce = nonce;
}

uint32_t tcp_isn_compute_keyed(const inet_flow *flow,
			       const uint64_t key[2], uint64_t now,
			       uint32_t nonce)
{
	struct tcp_isn_input input;
	uint32_t value;

	if (unlikely(!key))
		return 1;
	tcp_isn_material(flow, now, nonce, &input);
	value = (uint32_t)net_random_hash_key(key, &input, sizeof(input));
	return value ?: 1;
}

uint32_t tcp_new_isn(const inet_flow *flow)
{
	struct tcp_isn_input input;
	uint32_t value;

	tcp_isn_material(flow, timer_read_milliseconds(), net_random_u32(),
			 &input);
	value = (uint32_t)net_random_hash(&input, sizeof(input));
	return value ?: 1;
}

unsigned tcp_rto_backoff_locked(const tcp_endpoint*endpoint,unsigned current_ms){
	unsigned next;
	if(current_ms>=endpoint->rto_max_ms||current_ms>endpoint->rto_max_ms/2U)
		return endpoint->rto_max_ms;
	next=current_ms*2U;
	return MAX(next,endpoint->rto_min_ms);
}

unsigned tcp_delayed_ack_timeout_locked(const tcp_endpoint*endpoint){
	return MIN(TCP_DELAYED_ACK_MS,endpoint->delack_max_ms);
}

uint8_t tcp_receive_scale_locked(const tcp_endpoint*endpoint){
	size_t available=endpoint->receive_limit;
	uint8_t scale=0;
	if(endpoint->window_clamp)available=MIN(available,endpoint->window_clamp);
	while(scale<TCP_MAX_WINSHIFT&&(available>>scale)>TCP_MAXWIN)scale++;
	return scale;
}

size_t tcp_receive_window_bytes_locked(const tcp_endpoint*endpoint){
	size_t available,payload_available,used_bytes,used_charge;
	if(
		endpoint->receive_bytes>=endpoint->receive_limit||
		endpoint->out_of_order_bytes>endpoint->receive_limit-endpoint->receive_bytes||
		endpoint->receive_charge>=endpoint->receive_limit||
		endpoint->out_of_order_charge>endpoint->receive_limit-endpoint->receive_charge
	)return 0;
	used_bytes=endpoint->receive_bytes+endpoint->out_of_order_bytes;
	used_charge=endpoint->receive_charge+endpoint->out_of_order_charge;
	payload_available=endpoint->receive_limit-used_bytes;
	available=endpoint->receive_limit-used_charge;
	if(available<=sizeof(tcp_rx_chunk))return 0;
	available=MIN(payload_available,available-sizeof(tcp_rx_chunk));
	if(endpoint->window_clamp)available=MIN(available,endpoint->window_clamp);
	return available;
}

uint16_t tcp_syn_receive_window_locked(const tcp_endpoint*endpoint){
	return (uint16_t)MIN(
		tcp_receive_window_bytes_locked(endpoint),(size_t)TCP_MAXWIN
	);
}

uint16_t tcp_receive_window_locked(const tcp_endpoint*endpoint){
	size_t available=tcp_receive_window_bytes_locked(endpoint);
	unsigned scale=endpoint->window_scale_enabled?endpoint->rcv_wscale:0;
	size_t advertised=available>>scale;
	return (uint16_t)MIN(advertised,(size_t)TCP_MAXWIN);
}

bool tcp_sequence_in_receive_window_locked(
	const tcp_endpoint*endpoint,uint32_t sequence
){
	uint32_t window=(uint32_t)tcp_receive_window_bytes_locked(endpoint);
	return window&&!tcp_seq_before(sequence,endpoint->rcv_nxt)&&
		tcp_seq_before(sequence,endpoint->rcv_nxt+window);
}

tcp_tx_segment*tcp_segment_new(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,const void*data,size_t data_length
){
	return tcp_segment_new_scaled(
		flow,sequence,acknowledgement,flags,window,mss,TCP_WINDOW_SCALE_NONE,
		data,data_length
	);
}

static tcp_tx_segment*tcp_segment_new_source(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t window_scale,
	const tcp_sack_block*blocks,size_t sack_count,
	const void*data,size_t data_length,const socket_message*message,
	size_t message_offset,size_t message_length
){
	tcp_tx_segment*segment;
	struct tcphdr*header;
	uint8_t*options;
	int r;
	bool syn=has_bit(flags,TH_SYN);
	bool include_window_scale=window_scale<=TCP_MAX_WINSHIFT;
	size_t payload_length;
	if(unlikely(
		sack_count>TCP_SACK_BLOCK_MAX||
		(sack_count&&(!blocks||syn||!has_bit(flags,TH_ACK)))||
		(data_length&&!data)||(message_length&&!message)||
		SIZE_MAX-message_length<data_length
	))EPRET(EINVAL);
	payload_length=data_length+message_length;
	if(unlikely(
		has_bit(flags,TH_URG)&&(syn||!payload_length||payload_length>UINT16_MAX)
	))EPRET(EINVAL);
	size_t option_length=syn?TCPOLEN_MAXSEG+4U:0;
	if(syn&&include_window_scale)option_length+=4U;
	if(sack_count)option_length=4U+sack_count*TCP_SACK_BLOCK_LENGTH;
	size_t header_length=sizeof(*header)+option_length;
	size_t total;
	uint16_t checksum;
	if(unlikely(
		!flow||payload_length>UINT16_MAX-header_length
	))EPRET(EINVAL);
	total=header_length+payload_length;
	segment=malloc(sizeof(*segment)+total);
	if(unlikely(!segment))return NULL;
	memzero(segment,sizeof(*segment)+header_length);
	atomic_set(&segment->refs,1);
	segment->sequence=sequence;
	segment->end_sequence=sequence+(uint32_t)payload_length+
		(syn?1U:0U)+(has_bit(flags,TH_FIN)?1U:0U);
	segment->rto_ms=TCP_INITIAL_RTO_MS;
	segment->deadline=timer_read_milliseconds()+segment->rto_ms;
	segment->length=total;
	segment->payload_length=payload_length;
	segment->flags=flags;
	header=(struct tcphdr*)segment->packet;
	header->source=flow->local.port;
	header->dest=flow->remote.port;
	header->seq=htonl(sequence);
	header->ack_seq=htonl(acknowledgement);
	header->doff=(uint16_t)(header_length/4U);
	header->fin=has_bit(flags,TH_FIN)?1:0;
	header->syn=has_bit(flags,TH_SYN)?1:0;
	header->rst=has_bit(flags,TH_RST)?1:0;
	header->psh=has_bit(flags,TH_PUSH)?1:0;
	header->ack=has_bit(flags,TH_ACK)?1:0;
	header->urg=has_bit(flags,TH_URG)?1:0;
	if(header->urg)header->urg_ptr=htons((uint16_t)payload_length);
	header->window=htons(window);
	if(syn){
		options=segment->packet+sizeof(*header);
		options[0]=TCPOPT_MAXSEG;
		options[1]=TCPOLEN_MAXSEG;
		uint16_t advertised=htons((uint16_t)MIN(mss,(size_t)UINT16_MAX));
		memcpy(options+2,&advertised,sizeof(advertised));
		options[TCPOLEN_MAXSEG]=TCPOPT_SACK_PERMITTED;
		options[TCPOLEN_MAXSEG+1U]=TCPOLEN_SACK_PERMITTED;
		options[TCPOLEN_MAXSEG+2U]=TCPOPT_NOP;
		options[TCPOLEN_MAXSEG+3U]=TCPOPT_NOP;
		if(include_window_scale){
			options[TCPOLEN_MAXSEG+4U]=TCPOPT_NOP;
			options[TCPOLEN_MAXSEG+5U]=TCPOPT_WINDOW;
			options[TCPOLEN_MAXSEG+6U]=TCPOLEN_WINDOW;
			options[TCPOLEN_MAXSEG+7U]=window_scale;
		}
	}else if(sack_count){
		options=segment->packet+sizeof(*header);
		options[0]=TCPOPT_NOP;
		options[1]=TCPOPT_NOP;
		options[2]=TCPOPT_SACK;
		options[3]=(uint8_t)(TCP_SACK_OPTION_BASE+sack_count*TCP_SACK_BLOCK_LENGTH);
		for(size_t i=0;i<sack_count;i++){
			uint32_t left=htonl(blocks[i].left),right=htonl(blocks[i].right);
			memcpy(options+4U+i*TCP_SACK_BLOCK_LENGTH,&left,sizeof(left));
			memcpy(options+8U+i*TCP_SACK_BLOCK_LENGTH,&right,sizeof(right));
		}
	}
	if(data_length)
		memcpy(segment->packet+header_length,data,data_length);
	if(message_length&&(r=socket_message_read(
		message,message_offset,segment->packet+header_length+data_length,
		message_length
	))!=0){
		tcp_tx_put(segment);
		EPRET(r);
	}
	if(inet_flow_checksum(
		flow,IPPROTO_TCP,segment->packet,total,&checksum
	)!=0){
		tcp_tx_put(segment);
		return NULL;
	}
	header->check=checksum;
	return segment;
}

tcp_tx_segment*tcp_segment_new_scaled(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t window_scale,
	const void*data,size_t data_length
){
	return tcp_segment_new_source(
		flow,sequence,acknowledgement,flags,window,mss,window_scale,
		NULL,0,data,data_length,NULL,0,0
	);
}

tcp_tx_segment*tcp_segment_new_message(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,const socket_message*message,
	size_t message_offset,size_t data_length
){
	return tcp_segment_new_source(
		flow,sequence,acknowledgement,flags,window,mss,
		TCP_WINDOW_SCALE_NONE,NULL,0,NULL,0,message,message_offset,data_length
	);
}

tcp_tx_segment*tcp_segment_append_message(
	const inet_flow*flow,const tcp_tx_segment*prefix,
	uint32_t acknowledgement,uint8_t flags,uint16_t window,
	const socket_message*message,size_t message_offset,size_t data_length
){
	size_t header_length;
	if(unlikely(!prefix||!prefix->payload_length))EPRET(EINVAL);
	if(unlikely(prefix->payload_length>prefix->length))EPRET(EINVAL);
	header_length=prefix->length-prefix->payload_length;
	if(unlikely(
		header_length!=TCP_HEADER_MIN||
		(prefix->flags&~(TH_ACK|TH_PUSH))
	))EPRET(EINVAL);
	return tcp_segment_new_source(
		flow,prefix->sequence,acknowledgement,flags,window,0,
		TCP_WINDOW_SCALE_NONE,NULL,0,prefix->packet+header_length,
		prefix->payload_length,message,message_offset,data_length
	);
}

tcp_tx_segment*tcp_segment_new_sack(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,const tcp_sack_block*blocks,size_t count
){
	return tcp_segment_new_source(
		flow,sequence,acknowledgement,flags,window,0,
		TCP_WINDOW_SCALE_NONE,blocks,count,NULL,0,NULL,0,0
	);
}

static void tcp_timer_notify_locked(
	tcp_endpoint*endpoint,uint64_t before,uint64_t now
){
	if(tcp_timer_deadline_locked(endpoint,now)<before)
		wait_queue_wake(&tcp_timer_wait);
}

/* endpoint->lock is held by the caller; queue takes its own reference. */
void tcp_tx_queue_locked(tcp_endpoint*endpoint,tcp_tx_segment*segment){
	uint64_t now=timer_read_milliseconds();
	uint64_t before=tcp_timer_deadline_locked(endpoint,now);
	tcp_persist_stop_locked(endpoint);
	segment->transmit_started_ms=now;
	segment->rto_ms=endpoint->rto_ms;
	segment->deadline=now+segment->rto_ms;
	segment->queued=true;
	list_queue_push(&endpoint->retransmit,&segment->node);
	tcp_tx_get(segment);
	endpoint->snd_nxt=segment->end_sequence;
	endpoint->send_bytes+=segment->payload_length;
	if(!segment->transmitted)endpoint->notsent_bytes+=segment->payload_length;
	tcp_chrono_refresh_locked(endpoint,now);
	tcp_timer_notify_locked(endpoint,before,now);
}

/* endpoint->lock is held; old_tail also has a caller-owned reference. */
bool tcp_tx_replace_tail_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*old_tail,
	tcp_tx_segment*replacement,size_t appended
){
	uint64_t now=timer_read_milliseconds();
	uint64_t before;
	if(unlikely(
		!endpoint||!old_tail||!replacement||!appended||
		endpoint->retransmit.tail!=&old_tail->node||!old_tail->queued||
		old_tail->transmitted||old_tail->retransmitted||old_tail->sacked||
		old_tail->acknowledged_payload||old_tail->output_retry_pending||
		(old_tail->flags&~(TH_ACK|TH_PUSH))||
		(replacement->flags&~(TH_ACK|TH_PUSH))||
		old_tail->payload_length>SIZE_MAX-appended||
		endpoint->send_bytes>SIZE_MAX-appended||
		endpoint->snd_nxt!=old_tail->end_sequence||
		replacement->sequence!=old_tail->sequence||
		replacement->payload_length!=old_tail->payload_length+appended||
		replacement->end_sequence!=old_tail->end_sequence+(uint32_t)appended||
		replacement->queued||replacement->transmitted
	))return false;
	before=tcp_timer_deadline_locked(endpoint,now);
	list_queue_remove(&endpoint->retransmit,&old_tail->node);
	old_tail->queued=false;
	replacement->transmit_started_ms=old_tail->transmit_started_ms;
	replacement->rto_ms=old_tail->rto_ms;
	replacement->deadline=old_tail->deadline;
	replacement->queued=true;
	list_queue_push(&endpoint->retransmit,&replacement->node);
	tcp_tx_get(replacement);
	endpoint->snd_nxt=replacement->end_sequence;
	endpoint->send_bytes+=appended;
	endpoint->notsent_bytes+=appended;
	tcp_tx_put(old_tail);
	tcp_chrono_refresh_locked(endpoint,now);
	tcp_timer_notify_locked(endpoint,before,now);
	return true;
}

static void tcp_tx_output_retry_clear_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
){
	if(!endpoint||!segment||!segment->output_retry_pending)return;
	segment->output_retry_pending=false;
	if(endpoint->output_retry_count)endpoint->output_retry_count--;
}

void tcp_tx_mark_transmitted_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
){
	uint64_t now,before;
	if(!endpoint||!segment||segment->transmitted)return;
	now=timer_read_milliseconds();
	before=segment->queued?tcp_timer_deadline_locked(endpoint,now):UINT64_MAX;
	segment->transmitted=true;
	/* Loopback can ACK and retire the segment before this completion runs.
	 * Still count a successful first transmission even when !queued. */
	if(segment->queued){
		tcp_rate_segment_sent_time_locked(
			endpoint,segment,now,segment->sequence==endpoint->snd_una
		);
		segment->transmit_started_ms=now;
		segment->deadline=segment->rto_ms>UINT64_MAX-now?
			UINT64_MAX:now+segment->rto_ms;
		segment->corked=false;
		segment->nagle_pending=false;
		endpoint->notsent_bytes=endpoint->notsent_bytes>=segment->payload_length?
			endpoint->notsent_bytes-segment->payload_length:0;
		if(segment->payload_length)
			tcp_rate_check_app_limited_locked(endpoint);
		tcp_tx_output_retry_clear_locked(endpoint,segment);
		wait_queue_wake_all(&endpoint->write_wait);
		tcp_timer_notify_locked(endpoint,before,now);
	}
	if(segment->payload_length)endpoint->last_data_sent_ms=now;
	tcp_output_account_locked(endpoint,segment->payload_length);
}

void tcp_tx_initial_output_result_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,int error
){
	uint64_t now,deadline;
	if(!endpoint||!segment||segment->transmitted)return;
	if(!error){
		tcp_tx_mark_transmitted_locked(endpoint,segment);
		return;
	}
	segment->output_begun=false;
	if(
		!tcp_output_error_retryable(error)||!segment->queued||endpoint->closed
	)return;
	now=timer_read_milliseconds();
	deadline=TCP_RETRY_SCAN_MS>UINT64_MAX-now?
		UINT64_MAX:now+TCP_RETRY_SCAN_MS;
	if(!segment->output_retry_pending){
		segment->output_retry_pending=true;
		if(endpoint->output_retry_count<UINT_MAX)
			endpoint->output_retry_count++;
	}
	segment->deadline=deadline;
	wait_queue_wake(&tcp_timer_wait);
}

void tcp_tx_mark_transmitted(tcp_endpoint*endpoint,tcp_tx_segment*segment){
	if(!endpoint||!segment)return;
	spinlock_lock(&endpoint->lock);
	tcp_tx_mark_transmitted_locked(endpoint,segment);
	spinlock_unlock(&endpoint->lock);
}

void tcp_tx_initial_output_result(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,int error
){
	if(!endpoint||!segment)return;
	spinlock_lock(&endpoint->lock);
	tcp_tx_initial_output_result_locked(endpoint,segment,error);
	spinlock_unlock(&endpoint->lock);
}

static void tcp_ack_sent_locked(
	tcp_endpoint*endpoint,uint32_t acknowledgement,uint32_t sack_generation,
	bool control
){
	if(control)tcp_output_account_locked(endpoint,0);
	if(
		sack_generation&&endpoint->duplicate_sack_valid&&
		endpoint->duplicate_sack_generation==sack_generation
	)endpoint->duplicate_sack_valid=false;
	if(endpoint->ack_pending&&acknowledgement==endpoint->rcv_nxt){
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
	}
}

void tcp_ack_sent(
	tcp_endpoint*endpoint,uint32_t acknowledgement,uint32_t sack_generation
){
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	tcp_ack_sent_locked(endpoint,acknowledgement,sack_generation,false);
	spinlock_unlock(&endpoint->lock);
}

void tcp_control_ack_sent(
	tcp_endpoint*endpoint,uint32_t acknowledgement,uint32_t sack_generation
){
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	tcp_ack_sent_locked(endpoint,acknowledgement,sack_generation,true);
	spinlock_unlock(&endpoint->lock);
}

void tcp_ack_output_failed(
	tcp_endpoint*endpoint,uint32_t acknowledgement,int error
){
	uint64_t now,deadline;
	bool changed=false;
	if(!endpoint||!tcp_output_error_retryable(error))return;
	spinlock_lock(&endpoint->lock);
	if(
		endpoint->closed||endpoint->state==TCP_CLOSE||
		acknowledgement!=endpoint->rcv_nxt
	)goto unlock;
	now=timer_read_milliseconds();
	deadline=now>UINT64_MAX-TCP_RETRY_SCAN_MS?
		UINT64_MAX:now+TCP_RETRY_SCAN_MS;
	if(!endpoint->ack_pending){
		endpoint->ack_pending=true;
		changed=true;
	}
	if(!endpoint->ack_deadline||deadline<endpoint->ack_deadline){
		endpoint->ack_deadline=deadline;
		changed=true;
	}
	unlock:
	spinlock_unlock(&endpoint->lock);
	if(changed)wait_queue_wake(&tcp_timer_wait);
}

void tcp_segment_ack_sent(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment
){
	struct tcphdr header;
	if(
		!endpoint||!segment||!has_bit(segment->flags,TH_ACK)||
		segment->length<sizeof(header)
	)return;
	memcpy(&header,segment->packet,sizeof(header));
	tcp_ack_sent(endpoint,ntohl(header.ack_seq),0);
}

void tcp_tx_retire_locked(
	tcp_endpoint*endpoint,uint32_t acknowledgement,list_queue*retired
){
	list*node;
	uint32_t highest_sacked=0;
	uint32_t reordering_sequence=0;
	uint64_t now=timer_read_milliseconds();
	uint64_t before=tcp_timer_deadline_locked(endpoint,now);
	bool advanced=tcp_seq_after(acknowledgement,endpoint->snd_una);
	bool had_sacked=advanced&&tcp_highest_sacked_locked(
		endpoint,&highest_sacked
	);
	bool reordering=false;
	if(advanced&&(node=endpoint->retransmit.head)){
		uint64_t elapsed,sample;
		container_val(segment,node,tcp_tx_segment,node);
		if(
			segment->transmitted&&!segment->retransmitted&&!segment->rtt_sampled&&
			tcp_seq_after(acknowledgement,segment->sequence)
		){
			elapsed=now>=segment->transmit_started_ms?
				now-segment->transmit_started_ms:0;
			sample=elapsed>UINT32_MAX/1000U?
				UINT32_MAX:MAX(elapsed,UINT64_C(1))*1000U;
			segment->rtt_sampled=true;
			tcp_rtt_sample_locked(
				endpoint,(uint32_t)MIN(sample,(uint64_t)UINT32_MAX)
			);
		}
	}
	while((node=endpoint->retransmit.head)){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->payload_length){
			uint32_t payload_sequence=segment->sequence+
				(has_bit(segment->flags,TH_SYN)?1U:0U);
			size_t acknowledged=0,newly_acknowledged;
			if(tcp_seq_after(acknowledgement,payload_sequence))
				acknowledged=MIN(
					(size_t)(acknowledgement-payload_sequence),
					segment->payload_length
				);
			if(acknowledged>segment->acknowledged_payload){
				uint32_t first_new=payload_sequence+
					(uint32_t)segment->acknowledged_payload;
				if(
					!segment->sacked&&!segment->retransmitted&&had_sacked&&
					tcp_seq_before(first_new,highest_sacked)
				){
					if(!reordering||tcp_seq_before(first_new,reordering_sequence))
						reordering_sequence=first_new;
					reordering=true;
				}
				newly_acknowledged=
					acknowledged-segment->acknowledged_payload;
				if(segment->sacked)endpoint->sacked_bytes=
					endpoint->sacked_bytes>=newly_acknowledged?
						endpoint->sacked_bytes-newly_acknowledged:0;
				if(!segment->transmitted)endpoint->notsent_bytes=
					endpoint->notsent_bytes>=newly_acknowledged?
						endpoint->notsent_bytes-newly_acknowledged:0;
				segment->acknowledged_payload=acknowledged;
				if(acknowledged==segment->payload_length)
					tcp_segment_delivered_locked(endpoint,segment);
				if(endpoint->send_bytes>=newly_acknowledged)
					endpoint->send_bytes-=newly_acknowledged;
				else endpoint->send_bytes=0;
				endpoint->bytes_acked_total=
					UINT64_MAX-newly_acknowledged<
						endpoint->bytes_acked_total?UINT64_MAX:
						endpoint->bytes_acked_total+newly_acknowledged;
			}
		}
		if(tcp_seq_after(segment->end_sequence,acknowledgement))break;
		(void)list_queue_pop(&endpoint->retransmit);
		tcp_tx_output_retry_clear_locked(endpoint,segment);
		segment->queued=false;
		size_t unaccounted=segment->payload_length-
			segment->acknowledged_payload;
		if(segment->sacked)endpoint->sacked_bytes=
			endpoint->sacked_bytes>=unaccounted?
				endpoint->sacked_bytes-unaccounted:0;
		if(!segment->transmitted)endpoint->notsent_bytes=
			endpoint->notsent_bytes>=unaccounted?
				endpoint->notsent_bytes-unaccounted:0;
		if(endpoint->send_bytes>=unaccounted)
			endpoint->send_bytes-=unaccounted;
		else endpoint->send_bytes=0;
		endpoint->bytes_acked_total=UINT64_MAX-unaccounted<
			endpoint->bytes_acked_total?UINT64_MAX:
			endpoint->bytes_acked_total+unaccounted;
		list_queue_push(retired,&segment->node);
	}
	if(reordering)tcp_reordering_record_locked(
		endpoint,reordering_sequence,highest_sacked
	);
	if(advanced){
		endpoint->snd_una=acknowledgement;
		endpoint->rto_backoff=0;
		if(
			endpoint->rto_recovery_active&&
			!tcp_seq_before(endpoint->snd_una,endpoint->rto_recovery_point)
		)tcp_rto_recovery_finish_locked(endpoint,now);
		tcp_tx_segment*oldest=tcp_first_unsacked_locked(endpoint);
		if (oldest && oldest->transmitted) {
			oldest->retries=0;
			oldest->rto_ms=endpoint->rto_ms;
			oldest->rto_retry_pending=false;
			oldest->deadline=now+oldest->rto_ms;
		}
	}
	tcp_chrono_refresh_locked(endpoint,now);
	tcp_timer_notify_locked(endpoint,before,now);
	wait_queue_wake_all(&endpoint->write_wait);
}
