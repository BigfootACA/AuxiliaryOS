#include "tcp-private.h"

#define TCP_ECN_MASK 0x03U
#define TCP_ULP_NAME_MAX 16U

/* endpoint->send_lock is held by the caller. */
int tcp_flush_corked_locked(tcp_endpoint*endpoint){
	int first_error=0;
	if(!endpoint)return EINVAL;
	for(;;){
		tcp_tx_segment*segment=NULL;
		inet_flow flow;
		uint8_t hop_limit=0;
		bool dont_route=false;
		int r;
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed)goto unlock;
		segment=tcp_first_unsent_locked(endpoint);
		if(segment&&!segment->output_retry_pending){
			segment=tcp_tx_get(segment);
			flow=endpoint->flow;
			hop_limit=endpoint->hop_limit;
			dont_route=endpoint->dont_route;
		}else segment=NULL;
		unlock:
		spinlock_unlock(&endpoint->lock);
		if(!segment)break;
		r=tcp_tx_output(endpoint,&flow,segment,hop_limit,true,dont_route);
		if(!r)tcp_segment_ack_sent(endpoint,segment);
		tcp_tx_initial_output_result(endpoint,segment,r);
		tcp_tx_put(segment);
		if(!r)continue;
		if(tcp_output_error_retryable(r))break;
		first_error=r;
		tcp_endpoint_abort(endpoint,r);
		break;
	}
	return first_error;
}

int tcp_flush_corked(tcp_endpoint*endpoint){
	int r;
	if(!endpoint)return EINVAL;
	(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	r=tcp_flush_corked_locked(endpoint);
	tcp_send_unlock(endpoint);
	return r;
}

static int tcp_option_read_int(const socket_buffer*value,int*out){
	if(unlikely(!value||!out||value->length<sizeof(*out)))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

static int tcp_option_read_ip_int(const socket_buffer*value,int*out){
	uint8_t byte;
	if(unlikely(!value||!out))RET(EINVAL);
	if(value->length>=sizeof(*out))return socket_buffer_read(value,0,out,sizeof(*out));
	if(!value->length){
		*out=0;
		return 0;
	}
	if(socket_buffer_read(value,0,&byte,sizeof(byte))!=0)RET(EFAULT);
	*out=byte;
	return 0;
}

static int tcp_option_read_hop_limit(const socket_buffer*value,int*out){
	uint8_t byte;
	if(unlikely(!value||!out||!value->length))RET(EINVAL);
	if(value->length>=sizeof(*out))return socket_buffer_read(value,0,out,sizeof(*out));
	if(socket_buffer_read(value,0,&byte,sizeof(byte))!=0)RET(EFAULT);
	*out=byte;
	return 0;
}

int tcp_option_write_int(socket_buffer*value,socklen_t*length,int number){
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(number));
	if(copy&&socket_buffer_write(value,0,&number,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

int tcp_option_write_info(socket_buffer*value,socklen_t*length,const struct tcp_info*info){
	size_t copy;
	if(unlikely(!value||!length||!info))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(*info));
	if(copy&&socket_buffer_write(value,0,info,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int tcp_congestion_set(const socket_buffer*value){
	char name[TCP_CA_NAME_MAX];
	size_t length,limit;
	if(unlikely(!value||!value->length))RET(EINVAL);
	limit=MIN(value->length,sizeof(name)-1);
	for(length=0;length<limit;length++){
		if(unlikely(socket_buffer_read(value,length,&name[length],1)!=0))RET(EFAULT);
		if(!name[length])break;
	}
	name[length]=0;
	if(!strcmp(name,"reno"))return 0;
	return SETERR(ENOENT);
}

static int tcp_ulp_set(const socket_buffer*value){
	char byte;
	size_t length,limit;
	if(unlikely(!value||!value->length))RET(EINVAL);
	limit=MIN(value->length,(size_t)TCP_ULP_NAME_MAX-1U);
	for(length=0;length<limit;length++){
		if(unlikely(socket_buffer_read(value,length,&byte,1)!=0))RET(EFAULT);
		if(!byte)break;
	}
	return SETERR(ENOENT);
}

int tcp_congestion_get(socket_buffer*value,socklen_t*length){
	static const char name[TCP_CA_NAME_MAX]="reno";
	size_t copied;
	if(unlikely(!value||!length))RET(EINVAL);
	copied=MIN((size_t)*length,sizeof(name));
	if(copied&&unlikely(socket_buffer_write(value,0,name,copied)!=0))RET(EFAULT);
	*length=(socklen_t)copied;
	return 0;
}

uint32_t tcp_info_elapsed_ms(uint64_t now,uint64_t event){
	uint64_t elapsed;
	if(now<event)return 0;
	elapsed=now-event;
	return (uint32_t)MIN(elapsed,(uint64_t)UINT32_MAX);
}

void tcp_info_snapshot_locked(const tcp_endpoint*endpoint,struct tcp_info*info){
	const list*node;
	size_t mss=tcp_effective_mss_locked(endpoint);
	size_t receive_space=endpoint->window_clamp?
		MIN(endpoint->receive_limit,endpoint->window_clamp):
		endpoint->receive_limit;
	size_t receive_mss=endpoint->receive_mss?:
		MIN(endpoint->local_mss,(size_t)TCP_MSS_DEFAULT);
	uint64_t now=timer_read_milliseconds();
	uint64_t busy_time,rwnd_limited,sndbuf_limited;
	uint32_t unacked=0,sacked=0,retransmitted=0,current_retransmits=0;
	unsigned rto_ms=endpoint->rto_ms;
	memzero(info,sizeof(*info));
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->transmitted&&unacked<UINT32_MAX)unacked++;
		if(segment->sacked&&sacked<UINT32_MAX)sacked++;
		if(segment->retransmitted&&!segment->sacked&&retransmitted<UINT32_MAX)
			retransmitted++;
		current_retransmits=MAX(current_retransmits,segment->retries);
		if(node==endpoint->retransmit.head)rto_ms=segment->rto_ms;
	}
	info->tcpi_state=endpoint->state;
	info->tcpi_snd_cwnd=(uint32_t)MIN(
		MAX(endpoint->congestion_window/mss,(size_t)1),(size_t)UINT32_MAX
	);
	info->tcpi_pacing_rate=UINT64_MAX;
	info->tcpi_max_pacing_rate=UINT64_MAX;
	info->tcpi_reordering=endpoint->reordering;
	if(endpoint->state==TCP_LISTEN){
		info->tcpi_unacked=(uint32_t)MIN(endpoint->accept_count,UINT32_MAX);
		info->tcpi_sacked=(uint32_t)MIN(endpoint->backlog,UINT32_MAX);
		return;
	}
	if(endpoint->fast_recovery)info->tcpi_ca_state=TCP_CA_Recovery;
	else if(endpoint->rto_recovery_active)info->tcpi_ca_state=TCP_CA_Loss;
	else if(endpoint->duplicate_acks||sacked)info->tcpi_ca_state=TCP_CA_Disorder;
	else info->tcpi_ca_state=TCP_CA_Open;
	info->tcpi_retransmits=(uint8_t)MIN(current_retransmits,UINT8_MAX);
	info->tcpi_probes=(uint8_t)MIN(
		MAX(endpoint->keepalive_probes,endpoint->persist_probes),UINT8_MAX
	);
	info->tcpi_backoff=(uint8_t)MIN(
		endpoint->persist_active?endpoint->persist_backoff:endpoint->rto_backoff,
		UINT8_MAX
	);
	if(endpoint->window_scale_enabled){
		info->tcpi_options|=TCPI_OPT_WSCALE;
		info->tcpi_snd_wscale=endpoint->snd_wscale;
		info->tcpi_rcv_wscale=endpoint->rcv_wscale;
	}
	if(endpoint->sack_enabled)info->tcpi_options|=TCPI_OPT_SACK;
	info->tcpi_rto=(uint32_t)MIN((uint64_t)rto_ms*1000U,UINT32_MAX);
	info->tcpi_ato=tcp_delayed_ack_timeout_locked(endpoint)*1000U;
	info->tcpi_snd_mss=(uint32_t)MIN(mss,(size_t)UINT32_MAX);
	info->tcpi_rcv_mss=(uint32_t)MIN(
		MAX((size_t)1,MIN(receive_mss,endpoint->local_mss)),
		(size_t)UINT32_MAX
	);
	info->tcpi_unacked=unacked;
	info->tcpi_sacked=sacked;
	info->tcpi_lost=retransmitted;
	info->tcpi_retrans=retransmitted;
	info->tcpi_last_data_sent=tcp_info_elapsed_ms(
		now,endpoint->last_data_sent_ms
	);
	info->tcpi_last_data_recv=tcp_info_elapsed_ms(
		now,endpoint->last_data_received_ms
	);
	info->tcpi_last_ack_recv=tcp_info_elapsed_ms(
		now,endpoint->last_ack_received_ms
	);
	info->tcpi_pmtu=(uint32_t)MIN(
		endpoint->path_mss+TCP_HEADER_MIN+(endpoint->flow.local.address.family==AF_INET6?40U:20U),(size_t)UINT32_MAX
	);
	info->tcpi_rtt=endpoint->srtt_us;
	info->tcpi_rttvar=endpoint->rttvar_us;
	info->tcpi_rcv_ssthresh=(uint32_t)MIN(receive_space,(size_t)UINT32_MAX);
	info->tcpi_snd_ssthresh=endpoint->slow_start_threshold==SIZE_MAX?
		UINT32_MAX:(uint32_t)MIN(endpoint->slow_start_threshold/mss,(size_t)UINT32_MAX);
	info->tcpi_advmss=(uint32_t)MIN(endpoint->local_mss,(size_t)UINT32_MAX);
	info->tcpi_rcv_rtt=endpoint->receive_rtt_us;
	info->tcpi_rcv_space=(uint32_t)MIN(receive_space,(size_t)UINT32_MAX);
	info->tcpi_total_retrans=endpoint->total_retransmits;
	info->tcpi_bytes_acked=endpoint->bytes_acked_total;
	info->tcpi_bytes_received=endpoint->bytes_received_total;
	info->tcpi_segs_out=endpoint->segments_out;
	info->tcpi_segs_in=endpoint->segments_in;
	info->tcpi_notsent_bytes=(uint32_t)MIN(
		tcp_notsent_bytes_locked(endpoint),(size_t)UINT32_MAX
	);
	info->tcpi_min_rtt=endpoint->min_rtt_us;
	info->tcpi_data_segs_in=endpoint->data_segments_in;
	info->tcpi_data_segs_out=endpoint->data_segments_out;
	info->tcpi_delivery_rate_app_limited=endpoint->rate_app_limited;
	info->tcpi_delivery_rate=tcp_delivery_rate_locked(endpoint);
	rwnd_limited=tcp_chrono_time_us_locked(
		endpoint,TCP_CHRONO_RWND_LIMITED,now
	);
	sndbuf_limited=tcp_chrono_time_us_locked(
		endpoint,TCP_CHRONO_SNDBUF_LIMITED,now
	);
	busy_time=tcp_chrono_time_us_locked(endpoint,TCP_CHRONO_BUSY,now);
	busy_time=UINT64_MAX-rwnd_limited<busy_time?
		UINT64_MAX:busy_time+rwnd_limited;
	busy_time=UINT64_MAX-sndbuf_limited<busy_time?
		UINT64_MAX:busy_time+sndbuf_limited;
	info->tcpi_busy_time=busy_time;
	info->tcpi_rwnd_limited=rwnd_limited;
	info->tcpi_sndbuf_limited=sndbuf_limited;
	info->tcpi_delivered=endpoint->delivered_segments;
	info->tcpi_bytes_sent=endpoint->bytes_sent_total;
	info->tcpi_bytes_retrans=endpoint->bytes_retrans_total;
	info->tcpi_dsack_dups=endpoint->dsack_dups;
	info->tcpi_reord_seen=endpoint->reordering_events;
	info->tcpi_rcv_ooopack=endpoint->out_of_order_segments;
	info->tcpi_snd_wnd=endpoint->snd_wnd;
	info->tcpi_rcv_wnd=(uint32_t)MIN(
		tcp_receive_window_bytes_locked(endpoint),(size_t)UINT32_MAX
	);
	info->tcpi_total_rto=endpoint->total_rto;
	info->tcpi_total_rto_recoveries=endpoint->total_rto_recoveries;
	info->tcpi_total_rto_time=tcp_rto_time_locked(endpoint,now);
}

static size_t tcp_buffer_size(int requested){
	size_t size;
	if(requested<0)return TCP_BUFFER_MAX;
	if(!requested)return TCP_BUFFER_MIN;
	size=(size_t)requested;
	if(size>TCP_BUFFER_MAX/2U)return TCP_BUFFER_MAX;
	return MAX((size_t)TCP_BUFFER_MIN,MIN(size*2U,(size_t)TCP_BUFFER_MAX));
}

/* endpoint->lock is held by the caller. */
static uint64_t tcp_keepalive_idle_deadline_locked(const tcp_endpoint*endpoint,uint64_t now){
	uint64_t delay=(uint64_t)endpoint->keepalive_idle*1000U;
	uint64_t elapsed,remaining;
	if(!endpoint->keepalive||!tcp_keepalive_state_locked(endpoint))return 0;
	if(now<endpoint->keepalive_last_activity_ms)elapsed=0;
	else elapsed=now-endpoint->keepalive_last_activity_ms;
	if(elapsed>=delay)return now;
	remaining=delay-elapsed;
	return remaining>UINT64_MAX-now?UINT64_MAX:now+remaining;
}

int tcp_setsockopt(socket*sock,int level,int option,const socket_buffer*value){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_flow quickack_flow={0};
	tcp_sack_block quickack_blocks[TCP_SACK_BLOCK_MAX]={0};
	uint32_t quickack_sequence=0,quickack_acknowledgement=0;
	uint32_t quickack_sack_generation=0;
	size_t quickack_sack_count=0;
	uint16_t quickack_window=0;
	uint8_t quickack_hop_limit=0;
	int number,r;
	bool flush_cork=false,flush_quickack=false,wake_timer=false;
	bool wake_write=false;
	bool quickack_dont_route=false;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level==SOL_IP&&sock->domain==AF_INET&&option==IP_TOS){
		if((r=tcp_option_read_ip_int(value,&number))!=0)return r;
		spinlock_lock(&endpoint->lock);
		endpoint->tos=(uint8_t)(
			((uint8_t)number&~TCP_ECN_MASK)|(endpoint->tos&TCP_ECN_MASK)
		);
		endpoint->flow.tos=endpoint->tos;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level==SOL_IP&&sock->domain==AF_INET&&option==IP_TTL){
		if((r=tcp_option_read_hop_limit(value,&number))!=0)return r;
		if(number==-1)number=IPDEFTTL;
		else if(number<1||number>255)RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->hop_limit=(uint8_t)number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level==SOL_IPV6&&sock->domain==AF_INET6&&option==IPV6_TCLASS){
		if((r=tcp_option_read_int(value,&number))!=0)return r;
		if(number<-1||number>UINT8_MAX)RET(EINVAL);
		if(number==-1)number=0;
		spinlock_lock(&endpoint->lock);
		endpoint->traffic_class=(uint8_t)(
			((uint8_t)number&~TCP_ECN_MASK)|(endpoint->traffic_class&TCP_ECN_MASK)
		);
		endpoint->flow.traffic_class=endpoint->traffic_class;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(
		(level==SOL_IP&&sock->domain==AF_INET&&option==IP_MTU_DISCOVER)||
		(level==SOL_IPV6&&sock->domain==AF_INET6&&option==IPV6_MTU_DISCOVER)
	){
		if(level==SOL_IP)r=tcp_option_read_ip_int(value,&number);
		else r=tcp_option_read_int(value,&number);
		if(r)return r;
		if(number<IP_PMTUDISC_DONT||number>IP_PMTUDISC_OMIT)RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->pmtudisc=(uint8_t)number;
		endpoint->flow.pmtudisc=endpoint->pmtudisc;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level==SOL_IPV6&&sock->domain==AF_INET6&&option==IPV6_UNICAST_HOPS){
		if((r=tcp_option_read_int(value,&number))!=0)return r;
		if(number==-1)number=64;
		else if(number<0||number>255)RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->hop_limit=(uint8_t)number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level==SOL_TCP&&option==TCP_CONGESTION)return tcp_congestion_set(value);
	if(level==SOL_TCP&&option==TCP_ULP)return tcp_ulp_set(value);
	if((r=tcp_option_read_int(value,&number))!=0)return r;
	spinlock_lock(&endpoint->lock);
	if(level==SOL_SOCKET){
		switch(option){
			case SO_REUSEADDR:endpoint->reuse_address=number!=0;break;
			case SO_REUSEPORT:endpoint->reuse_port=number!=0;break;
			case SO_DONTROUTE:endpoint->dont_route=number!=0;break;
			case SO_KEEPALIVE:{
				bool enabled=number!=0;
				if(enabled==endpoint->keepalive)break;
				endpoint->keepalive=enabled;
				endpoint->keepalive_deadline=0;
				if(!enabled)break;
				if(tcp_keepalive_state_locked(endpoint)){
					uint64_t now=timer_read_milliseconds();
					uint64_t delay=(uint64_t)endpoint->keepalive_idle*1000U;
					endpoint->keepalive_deadline=delay>UINT64_MAX-now?
						UINT64_MAX:now+delay;
					wake_timer=true;
				}
				break;
			}
			case SO_RCVBUF:
				endpoint->receive_limit=tcp_buffer_size(number);
				endpoint->window_clamp=MAX(
					endpoint->receive_limit/2U,(size_t)TCP_WINDOW_CLAMP_MIN
				);
				break;
			case SO_SNDBUF:
				endpoint->send_limit=tcp_buffer_size(number);
				tcp_chrono_refresh_locked(endpoint,timer_read_milliseconds());
				wake_write=true;
				break;
			default:r=ENOPROTOOPT;break;
		}
	}else if(level==SOL_TCP){
		switch(option){
			case TCP_NODELAY:
				endpoint->nodelay=number!=0;
				/* Linux pushes queued data when NODELAY is enabled, even
				 * while TCP_CORK remains set for subsequent writes. */
				flush_cork=number!=0;
				break;
			case TCP_THIN_DUPACK:
				if(number<0||number>1)r=EINVAL;
				break;
			case TCP_THIN_LINEAR_TIMEOUTS:
				if(number<0||number>1)r=EINVAL;
				else endpoint->thin_lto=number!=0;
				break;
			case TCP_INQ:
				if(number<0||number>1)r=EINVAL;
				else endpoint->recvmsg_inq=number!=0;
				break;
			case TCP_MAXSEG:
				if(number&&(number<(int)TCP_USER_MSS_MIN||number>(int)TCP_USER_MSS_MAX))r=EINVAL;
				else{
					endpoint->user_mss=(size_t)number;
					if(endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN)
						endpoint->local_mss=number?MIN((size_t)number,endpoint->path_mss):endpoint->path_mss;
				}
				break;
			case TCP_KEEPIDLE:
				if(number<1||number>(int)TCP_KEEPIDLE_MAX)r=EINVAL;
				else{
					uint64_t old_deadline=endpoint->keepalive_deadline;
					endpoint->keepalive_idle=(unsigned)number;
					endpoint->keepalive_deadline=tcp_keepalive_idle_deadline_locked(
						endpoint,timer_read_milliseconds()
					);
					wake_timer=endpoint->keepalive_deadline&&(
						!old_deadline||endpoint->keepalive_deadline<old_deadline
					);
				}
				break;
			case TCP_KEEPINTVL:
				if(number<1||number>(int)TCP_KEEPINTVL_MAX)r=EINVAL;
				else endpoint->keepalive_interval=(unsigned)number;
				break;
			case TCP_KEEPCNT:
				if(number<1||number>(int)TCP_KEEPCNT_MAX)r=EINVAL;
				else endpoint->keepalive_count=(unsigned)number;
				break;
			case TCP_SYNCNT:
				if(number<1||number>(int)TCP_SYNCNT_MAX)r=EINVAL;
				else endpoint->syn_retries=(unsigned)number;
				break;
			case TCP_LINGER2:
				if(number<0)number=-1;
				else if(number>TCP_FIN_WAIT2_MAX_SECONDS)number=TCP_FIN_WAIT2_MAX_SECONDS;
				endpoint->linger2=number;
				break;
			case TCP_DEFER_ACCEPT:
				endpoint->defer_accept_retries=tcp_defer_accept_retries(number);
				endpoint->defer_deadline=0;
				wait_queue_wake(&tcp_timer_wait);
				break;
			case TCP_CORK:
				flush_cork=endpoint->cork&&number==0;
				endpoint->cork=number!=0;
				break;
			case TCP_QUICKACK:
				endpoint->quickack=number?TCP_QUICKACK_INITIAL:0;
				flush_quickack=number&&!endpoint->closed&&endpoint->ack_pending&&
					(endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT);
				if(flush_quickack){
					endpoint->ack_pending=false;
					endpoint->ack_deadline=0;
					quickack_flow=endpoint->flow;
					quickack_sequence=tcp_acceptable_sequence_locked(endpoint);
					quickack_acknowledgement=endpoint->rcv_nxt;
					quickack_window=tcp_receive_window_locked(endpoint);
					quickack_hop_limit=endpoint->hop_limit;
					quickack_dont_route=endpoint->dont_route;
					quickack_sack_count=tcp_sack_blocks_locked(
						endpoint,quickack_blocks,ARRAY_SIZE(quickack_blocks),
						&quickack_sack_generation
					);
				}
				break;
			case TCP_TIMESTAMP:r=EPERM;break;
			case TCP_FASTOPEN:
				if(number<0||
					(endpoint->state!=TCP_CLOSE&&endpoint->state!=TCP_LISTEN))r=EINVAL;
				else if(number)r=EOPNOTSUPP;
				break;
			case TCP_FASTOPEN_CONNECT:
				if(number<0||number>1)r=EINVAL;
				else r=EOPNOTSUPP;
				break;
			case TCP_FASTOPEN_NO_COOKIE:
				if(number<0||number>1)r=EINVAL;
				else if(endpoint->state!=TCP_CLOSE&&endpoint->state!=TCP_LISTEN)r=EINVAL;
				else endpoint->fastopen_no_cookie=number!=0;
				break;
			case TCP_USER_TIMEOUT:
				if(number<0)r=EINVAL;
				else{
					endpoint->user_timeout_ms=(unsigned)number;
					wait_queue_wake(&tcp_timer_wait);
				}
				break;
			case TCP_RTO_MAX_MS:
				if(number<(int)TCP_RTO_MAX_MIN_MS||number>(int)TCP_RTO_MAX_DEFAULT_MS)r=EINVAL;
				else endpoint->rto_max_ms=(unsigned)number;
				break;
			case TCP_RTO_MIN_US:{
				unsigned milliseconds;
				if(number<0){
					r=EINVAL;
					break;
				}
				milliseconds=(unsigned)number/1000U+((unsigned)number%1000U?1U:0U);
				if(milliseconds<TCP_TIMEOUT_MIN_MS||milliseconds>TCP_RTO_MIN_DEFAULT_MS)r=EINVAL;
				else endpoint->rto_min_ms=milliseconds;
				break;
			}
			case TCP_DELACK_MAX_US:{
				unsigned milliseconds;
				if(number<0){
					r=EINVAL;
					break;
				}
				milliseconds=(unsigned)number/1000U+((unsigned)number%1000U?1U:0U);
				if(milliseconds<TCP_TIMEOUT_MIN_MS||milliseconds>TCP_DELACK_MAX_DEFAULT_MS)r=EINVAL;
				else endpoint->delack_max_ms=milliseconds;
				break;
			}
			case TCP_NOTSENT_LOWAT:
				endpoint->notsent_lowat=(uint32_t)number;
				wait_queue_wake_all(&endpoint->write_wait);
				break;
			case TCP_WINDOW_CLAMP:
				if(!number){
					if(endpoint->state!=TCP_CLOSE)r=EINVAL;
					else endpoint->window_clamp=0;
				}else endpoint->window_clamp=(size_t)MAX(number,(int)TCP_WINDOW_CLAMP_MIN);
				break;
			default:r=ENOPROTOOPT;break;
		}
	}else if(level==SOL_IPV6&&sock->domain==AF_INET6){
		if(option==IPV6_V6ONLY){
			if(endpoint->bound)r=EINVAL;
			else endpoint->v6_only=number!=0;
		}else r=ENOPROTOOPT;
	}else r=ENOPROTOOPT;
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(wake_write)wait_queue_wake_all(&endpoint->write_wait);
	if(wake_timer)wait_queue_wake(&tcp_timer_wait);
	if(flush_quickack){
		int quickack_error=tcp_control_output_sack(
			&quickack_flow,quickack_sequence,quickack_acknowledgement,
			quickack_window,quickack_blocks,quickack_sack_count,
			quickack_hop_limit,quickack_dont_route
		);
		if(!quickack_error)
			tcp_control_ack_sent(
				endpoint,quickack_acknowledgement,
				quickack_sack_generation
			);
		else tcp_ack_output_failed(
			endpoint,quickack_acknowledgement,quickack_error
		);
	}
	if(flush_cork&&(r=tcp_flush_corked(endpoint))!=0)return SETERR(r);
	return 0;
}
