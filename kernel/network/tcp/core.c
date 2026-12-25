#include "tcp-private.h"

static_assert(sizeof(struct tcphdr)==TCP_HEADER_MIN,"TCP header ABI mismatch");
static_assert(
	offsetof(tcp_tx_segment,packet)%4U==0,
	"TCP packet storage must be 32-bit aligned"
);

spinlock tcp_table_lock=spinlock_initiator;
tcp_endpoint*tcp_table[TCP_HASH_SIZE];
wait_queue tcp_timer_wait=wait_queue_initiator("tcp-timer");
task*tcp_timer_task;

/* Lock order: tcp_table_lock -> listener endpoint -> child endpoint. */

bool tcp_seq_before(uint32_t first,uint32_t second){
	return (int32_t)(first-second)<0;
}

bool tcp_seq_after(uint32_t first,uint32_t second){
	return tcp_seq_before(second,first);
}

bool tcp_seq_between(
	uint32_t value,uint32_t first,uint32_t last
){
	return !tcp_seq_before(value,first)&&!tcp_seq_after(value,last);
}

uint32_t tcp_outstanding_locked(const tcp_endpoint*endpoint){
	return endpoint->snd_nxt-endpoint->snd_una;
}

uint32_t tcp_inflight_locked(const tcp_endpoint*endpoint){
	uint32_t inflight=tcp_outstanding_locked(endpoint);
	size_t sacked;
	if(!endpoint->retransmit.head)return 0;
	sacked=MIN(endpoint->sacked_bytes,(size_t)UINT32_MAX);
	return sacked>=inflight?0:inflight-(uint32_t)sacked;
}

tcp_tx_segment*tcp_first_unsacked_locked(tcp_endpoint*endpoint){
	list*node;
	if(!endpoint)return NULL;
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		if(!segment->sacked||(segment->flags&(TH_SYN|TH_FIN)))return segment;
	}
	return NULL;
}

tcp_tx_segment*tcp_first_unsent_locked(tcp_endpoint*endpoint){
	list*node;
	tcp_tx_segment*first=NULL;
	if(!endpoint)return NULL;
	for(node=endpoint->retransmit.tail;node;node=node->prev){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->transmitted)break;
		first=segment;
	}
	return first;
}

/* What Nagle or corking holds back is numbered already, but the peer knows nothing of it. */
uint32_t tcp_sent_sequence_locked(const tcp_endpoint*endpoint){
	const list*node;
	uint32_t sequence=endpoint->snd_nxt;
	for(node=endpoint->retransmit.tail;node;node=node->prev){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->transmitted||segment->output_begun)break;
		sequence=segment->sequence;
	}
	return sequence;
}

bool tcp_highest_sacked_locked(
	const tcp_endpoint*endpoint,uint32_t*sequence
){
	const list*node;
	bool found=false;
	if(!endpoint||!sequence||!endpoint->sacked_bytes)return false;
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		uint32_t right=segment->sequence+
			(has_bit(segment->flags,TH_SYN)?1U:0U)+
			(uint32_t)segment->payload_length;
		if(segment->sacked&&(!found||tcp_seq_after(right,*sequence))){
			*sequence=right;
			found=true;
		}
	}
	return found;
}

uint64_t tcp_delivery_rate_locked(const tcp_endpoint*endpoint){
	uint64_t bytes,quotient,remainder,rate;
	size_t mss;
	if(!endpoint||!endpoint->rate_delivered||!endpoint->rate_interval_us)
		return 0;
	mss=tcp_effective_mss_locked(endpoint);
	if(endpoint->rate_delivered>UINT64_MAX/mss)return UINT64_MAX;
	bytes=(uint64_t)endpoint->rate_delivered*mss;
	quotient=bytes/endpoint->rate_interval_us;
	remainder=bytes%endpoint->rate_interval_us;
	if(quotient>UINT64_MAX/UINT64_C(1000000))return UINT64_MAX;
	rate=quotient*UINT64_C(1000000);
	rate+=remainder*UINT64_C(1000000)/endpoint->rate_interval_us;
	return rate;
}

void tcp_rate_segment_sent_time_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now,bool restart
){
	if(!endpoint||!segment||!segment->payload_length)return;
	if(!endpoint->rate_measure_active||restart){
		endpoint->rate_first_tx_ms=now;
		endpoint->rate_delivered_ms=now;
		endpoint->rate_measure_active=true;
	}
	segment->rate_first_tx_ms=endpoint->rate_first_tx_ms;
	segment->rate_delivered_ms=endpoint->rate_delivered_ms;
	segment->rate_transmit_ms=now;
	segment->rate_prior_delivered=endpoint->delivered_segments;
	segment->rate_snapshot_valid=true;
	segment->rate_app_limited=endpoint->rate_app_limited_active;
}

void tcp_rate_check_app_limited_locked(tcp_endpoint*endpoint){
	size_t mss,flight,send_window;
	uint32_t until;
	if(!endpoint||endpoint->notsent_bytes)return;
	flight=(size_t)tcp_outstanding_locked(endpoint);
	send_window=MIN(endpoint->congestion_window,(size_t)endpoint->snd_wnd);
	if(!send_window||flight>=send_window)return;
	mss=tcp_effective_mss_locked(endpoint);
	flight=flight/mss+(flight%mss?1U:0U);
	if(!endpoint->delivered_segments&&!flight)until=1;
	else if(flight>UINT32_MAX-endpoint->delivered_segments)
		until=UINT32_MAX;
	else until=endpoint->delivered_segments+(uint32_t)flight;
	endpoint->rate_app_limited_until=until;
	endpoint->rate_app_limited_active=true;
}

void tcp_segment_delivered_time_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now
){
	uint64_t send_elapsed,ack_elapsed,interval_ms;
	uint32_t delivered,interval_us;
	if(!endpoint||!segment||!segment->payload_length||segment->delivered)return;
	segment->delivered=true;
	if(endpoint->delivered_segments<UINT32_MAX)
		endpoint->delivered_segments++;
	if(
		endpoint->rate_app_limited_active&&
		tcp_seq_after(
			endpoint->delivered_segments,endpoint->rate_app_limited_until
		)
	)endpoint->rate_app_limited_active=false;
	if(!segment->rate_snapshot_valid)goto timestamps;
	if(endpoint->delivered_segments<=segment->rate_prior_delivered)
		goto timestamps;
	delivered=endpoint->delivered_segments-segment->rate_prior_delivered;
	send_elapsed=segment->rate_transmit_ms>=segment->rate_first_tx_ms?
		segment->rate_transmit_ms-segment->rate_first_tx_ms:0;
	ack_elapsed=now>=segment->rate_delivered_ms?
		now-segment->rate_delivered_ms:0;
	interval_ms=MAX(send_elapsed,ack_elapsed);
	interval_us=interval_ms>UINT32_MAX/1000U?
		UINT32_MAX:(uint32_t)(MAX(interval_ms,UINT64_C(1))*1000U);
	if(endpoint->min_rtt_us&&interval_us<endpoint->min_rtt_us)
		goto timestamps;
	if(
		segment->rate_app_limited&&endpoint->rate_delivered&&
		(uint64_t)delivered*endpoint->rate_interval_us<
			(uint64_t)endpoint->rate_delivered*interval_us
	)goto timestamps;
	endpoint->rate_delivered=delivered;
	endpoint->rate_interval_us=interval_us;
	endpoint->rate_app_limited=segment->rate_app_limited;
	timestamps:
	endpoint->rate_delivered_ms=now;
	if(
		!endpoint->rate_measure_active||
		segment->rate_transmit_ms>=endpoint->rate_first_tx_ms
	)endpoint->rate_first_tx_ms=segment->rate_transmit_ms;
	endpoint->rate_measure_active=true;
}

void tcp_segment_delivered_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
){
	tcp_segment_delivered_time_locked(
		endpoint,segment,timer_read_milliseconds()
	);
}

void tcp_reordering_record_locked(
	tcp_endpoint*endpoint,uint32_t low_sequence,uint32_t high_sequence
){
	size_t mss,metric;
	uint32_t distance;
	if(!endpoint||!tcp_seq_before(low_sequence,high_sequence))return;
	mss=tcp_effective_mss_locked(endpoint);
	distance=high_sequence-low_sequence;
	metric=((uint64_t)distance+mss-1U)/mss;
	endpoint->reordering=(uint32_t)MAX(
		endpoint->reordering,MIN(metric,(size_t)TCP_REORDERING_MAX)
	);
	if(endpoint->reordering_events<UINT32_MAX)
		endpoint->reordering_events++;
}

void tcp_sack_clear_locked(tcp_endpoint*endpoint){
	list*node;
	if(!endpoint)return;
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		segment->sacked=false;
	}
	endpoint->sacked_bytes=0;
}

uint32_t tcp_peer_window_locked(const tcp_endpoint*endpoint,uint16_t window){
	uint32_t value=window;
	if(endpoint->window_scale_enabled&&endpoint->snd_wscale)
		value=UINT32_MAX>>endpoint->snd_wscale<value?
			UINT32_MAX:value<<endpoint->snd_wscale;
	return value;
}

size_t tcp_effective_mss_locked(const tcp_endpoint*endpoint){
	return MAX((size_t)1,MIN(endpoint->local_mss,endpoint->peer_mss));
}

void tcp_output_account_locked(tcp_endpoint*endpoint,size_t payload){
	if(endpoint->segments_out<UINT32_MAX)endpoint->segments_out++;
	if(!payload)return;
	if(endpoint->data_segments_out<UINT32_MAX)endpoint->data_segments_out++;
	endpoint->bytes_sent_total=UINT64_MAX-payload<endpoint->bytes_sent_total?
		UINT64_MAX:endpoint->bytes_sent_total+payload;
}

void tcp_retransmit_account_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
){
	size_t payload=segment->acknowledged_payload<segment->payload_length?
		segment->payload_length-segment->acknowledged_payload:0;
	segment->retransmitted=true;
	if(endpoint->total_retransmits<UINT_MAX)endpoint->total_retransmits++;
	tcp_output_account_locked(endpoint,payload);
	endpoint->bytes_retrans_total=UINT64_MAX-payload<endpoint->bytes_retrans_total?
		UINT64_MAX:endpoint->bytes_retrans_total+payload;
}

bool tcp_output_error_retryable(int error){
	return error==EAGAIN||error==EINTR||error==ENOMEM||error==ENOBUFS;
}

size_t tcp_initial_congestion_window(size_t mss){
	mss=MAX(mss,(size_t)1);
	return MIN(10U*mss,MAX(2U*mss,(size_t)14600U));
}

size_t tcp_recovery_add_locked(
	const tcp_endpoint*endpoint,size_t value,size_t increase
){
	value=SIZE_MAX-increase<value?SIZE_MAX:value+increase;
	return MIN(value,endpoint->send_limit);
}

void tcp_recovery_reset_locked(tcp_endpoint*endpoint){
	endpoint->duplicate_acks=0;
	endpoint->recovery_point=0;
	endpoint->fast_recovery=false;
}

void tcp_congestion_reset_locked(tcp_endpoint*endpoint){
	endpoint->congestion_window=tcp_initial_congestion_window(
		tcp_effective_mss_locked(endpoint)
	);
	endpoint->slow_start_threshold=SIZE_MAX;
	endpoint->congestion_acked=0;
	endpoint->bytes_retrans_total=0;
	endpoint->delivered_segments=0;
	endpoint->rate_first_tx_ms=0;
	endpoint->rate_delivered_ms=0;
	endpoint->rate_delivered=0;
	endpoint->rate_interval_us=0;
	endpoint->rate_app_limited_until=0;
	endpoint->rate_measure_active=false;
	endpoint->rate_app_limited=false;
	endpoint->rate_app_limited_active=true;
	endpoint->reordering=TCP_REORDERING_DEFAULT;
	endpoint->dsack_dups=0;
	endpoint->reordering_events=0;
	endpoint->out_of_order_segments=0;
	endpoint->out_of_order_chunks = 0;
	endpoint->duplicate_sack_valid=false;
	endpoint->receive_sack_generation=0;
	tcp_recovery_reset_locked(endpoint);
}

void tcp_congestion_ack_locked(tcp_endpoint*endpoint,uint32_t acked){
	size_t mss=tcp_effective_mss_locked(endpoint),credit=(size_t)acked;
	size_t increase,delta;
	if(!acked||(endpoint->state!=TCP_ESTABLISHED&&
		endpoint->state!=TCP_CLOSE_WAIT&&endpoint->state!=TCP_FIN_WAIT1&&
		endpoint->state!=TCP_FIN_WAIT2))return;
	if(endpoint->congestion_window<endpoint->slow_start_threshold){
		credit=MIN(credit,mss>SIZE_MAX/2U?SIZE_MAX:2U*mss);
		increase=MIN(
			credit,
			endpoint->slow_start_threshold-endpoint->congestion_window
		);
		endpoint->congestion_window=tcp_recovery_add_locked(
			endpoint,endpoint->congestion_window,increase
		);
		if(endpoint->congestion_window<endpoint->slow_start_threshold)return;
		credit-=increase;
		if(!credit)return;
	}
	endpoint->congestion_acked=SIZE_MAX-credit<endpoint->congestion_acked?
		SIZE_MAX:endpoint->congestion_acked+credit;
	if(!endpoint->congestion_window)return;
	delta=endpoint->congestion_acked/endpoint->congestion_window;
	if(!delta)return;
	endpoint->congestion_acked-=delta*endpoint->congestion_window;
	increase=delta>SIZE_MAX/mss?SIZE_MAX:delta*mss;
	endpoint->congestion_window=tcp_recovery_add_locked(
		endpoint,endpoint->congestion_window,increase
	);
}

void tcp_congestion_timeout_locked(tcp_endpoint*endpoint){
	const list*node;
	size_t mss=tcp_effective_mss_locked(endpoint);
	size_t flight=(size_t)tcp_inflight_locked(endpoint);
	unsigned sacked=0;
	for(node=endpoint->retransmit.head;node;node=node->next){
		container_val(segment,node,tcp_tx_segment,node);
		if(segment->sacked&&sacked<UINT_MAX)sacked++;
	}
	if(!endpoint->fast_recovery&&sacked>=TCP_REORDERING_DEFAULT)
		endpoint->reordering=MIN(
			endpoint->reordering,(uint32_t)TCP_REORDERING_DEFAULT
		);
	tcp_sack_clear_locked(endpoint);
	endpoint->slow_start_threshold=MAX(flight/2U,2U*mss);
	endpoint->congestion_window=mss;
	endpoint->congestion_acked=0;
	tcp_recovery_reset_locked(endpoint);
	wait_queue_wake_all(&endpoint->write_wait);
}

uint32_t tcp_rto_time_locked(const tcp_endpoint*endpoint,uint64_t now){
	uint64_t elapsed=0;
	uint32_t added;
	if(endpoint->rto_recovery_active&&now>=endpoint->rto_recovery_started_ms)
		elapsed=now-endpoint->rto_recovery_started_ms;
	added=(uint32_t)MIN(elapsed,(uint64_t)UINT32_MAX);
	return UINT32_MAX-added<endpoint->total_rto_time_ms?
		UINT32_MAX:endpoint->total_rto_time_ms+added;
}

void tcp_rto_account_locked(tcp_endpoint*endpoint,uint64_t now){
	if(endpoint->total_rto<UINT16_MAX)endpoint->total_rto++;
	if(endpoint->rto_recovery_active)return;
	if(endpoint->total_rto_recoveries<UINT16_MAX)
		endpoint->total_rto_recoveries++;
	endpoint->rto_recovery_started_ms=now;
	endpoint->rto_recovery_point=tcp_sent_sequence_locked(endpoint);
	endpoint->rto_recovery_active=true;
}

void tcp_rto_recovery_finish_locked(tcp_endpoint*endpoint,uint64_t now){
	if(!endpoint->rto_recovery_active)return;
	endpoint->total_rto_time_ms=tcp_rto_time_locked(endpoint,now);
	endpoint->rto_recovery_started_ms=0;
	endpoint->rto_recovery_point=0;
	endpoint->rto_backoff=0;
	endpoint->rto_recovery_active=false;
}

static void tcp_chrono_set_locked(
	tcp_endpoint*endpoint,tcp_chrono_type type,uint64_t now
){
	tcp_chrono_type old=endpoint->chrono_type;
	if(old==type)return;
	if(old>TCP_CHRONO_UNSPEC&&old<TCP_CHRONO_MAX){
		uint64_t elapsed=now>=endpoint->chrono_started_ms?
			now-endpoint->chrono_started_ms:0;
		uint64_t*total=&endpoint->chrono_time_ms[old-1];
		*total=UINT64_MAX-elapsed<*total?UINT64_MAX:*total+elapsed;
	}
	endpoint->chrono_started_ms=now;
	endpoint->chrono_type=type;
}

void tcp_chrono_refresh_locked(tcp_endpoint*endpoint,uint64_t now){
	tcp_chrono_type type=TCP_CHRONO_UNSPEC;
	if(!endpoint->closed&&endpoint->send_waiters&&endpoint->send_bytes>=endpoint->send_limit)
		type=TCP_CHRONO_SNDBUF_LIMITED;
	else if(
		!endpoint->closed&&endpoint->send_waiters&&
		tcp_outstanding_locked(endpoint)>=endpoint->snd_wnd
	)type=TCP_CHRONO_RWND_LIMITED;
	else if(!endpoint->closed&&endpoint->retransmit.head)type=TCP_CHRONO_BUSY;
	tcp_chrono_set_locked(endpoint,type,now);
}

uint64_t tcp_chrono_time_us_locked(
	const tcp_endpoint*endpoint,tcp_chrono_type type,uint64_t now
){
	uint64_t milliseconds,elapsed=0;
	if(type<=TCP_CHRONO_UNSPEC||type>=TCP_CHRONO_MAX)return 0;
	milliseconds=endpoint->chrono_time_ms[type-1];
	if(endpoint->chrono_type==type&&now>=endpoint->chrono_started_ms)
		elapsed=now-endpoint->chrono_started_ms;
	milliseconds=UINT64_MAX-elapsed<milliseconds?
		UINT64_MAX:milliseconds+elapsed;
	return milliseconds>UINT64_MAX/1000U?
		UINT64_MAX:milliseconds*1000U;
}

bool tcp_duplicate_ack_locked(
	const tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t data_length
){
	if(
		endpoint->state!=TCP_ESTABLISHED&&endpoint->state!=TCP_CLOSE_WAIT&&
		endpoint->state!=TCP_FIN_WAIT1&&endpoint->state!=TCP_FIN_WAIT2
	)
		return false;
	return has_bit(flags,TH_ACK)&&acknowledgement==endpoint->snd_una&&
		endpoint->snd_una!=tcp_sent_sequence_locked(endpoint)&&endpoint->send_bytes&&
		sequence==endpoint->rcv_nxt&&!data_length&&
		!(flags&~(TH_ACK|TH_ECE|TH_CWR))&&
		tcp_peer_window_locked(endpoint,window)==endpoint->snd_wnd;
}

/* Return the oldest unsacked segment with a reference for fast retransmit. */
tcp_tx_segment*tcp_duplicate_ack_update_locked(
	tcp_endpoint*endpoint
){
	size_t mss=tcp_effective_mss_locked(endpoint),window;
	unsigned threshold=MAX(endpoint->reordering,1U);
	if(endpoint->duplicate_acks<UINT_MAX)endpoint->duplicate_acks++;
	if(endpoint->fast_recovery){
		endpoint->congestion_window=tcp_recovery_add_locked(
			endpoint,endpoint->congestion_window,mss
		);
		wait_queue_wake_all(&endpoint->write_wait);
		return NULL;
	}
	tcp_tx_segment*oldest=tcp_first_unsacked_locked(endpoint);
	if(endpoint->duplicate_acks!=threshold||!oldest||(!oldest->transmitted&&!oldest->output_begun))return NULL;
	{
		size_t flight=(size_t)tcp_inflight_locked(endpoint);
		endpoint->slow_start_threshold=MAX(flight/2U,2U*mss);
		window=endpoint->slow_start_threshold;
		for(unsigned i=0;i<threshold;i++)
			window=tcp_recovery_add_locked(endpoint,window,mss);
		endpoint->congestion_window=window;
		endpoint->congestion_acked=0;
		endpoint->recovery_point=tcp_sent_sequence_locked(endpoint);
		endpoint->fast_recovery=true;
		oldest->deadline=timer_read_milliseconds()+oldest->rto_ms;
		tcp_retransmit_account_locked(endpoint,oldest);
		wait_queue_wake(&tcp_timer_wait);
		wait_queue_wake_all(&endpoint->write_wait);
		return tcp_tx_get(oldest);
	}
}

/* The one for a segment without data, inside a peer window that shrank below what was sent. */
uint32_t tcp_acceptable_sequence_locked(const tcp_endpoint*endpoint){
	uint32_t window_end=endpoint->snd_una+endpoint->snd_wnd;
	uint32_t sent=tcp_sent_sequence_locked(endpoint);
	return tcp_seq_before(window_end,sent)?window_end:sent;
}

bool tcp_send_window_allows_locked(
	const tcp_endpoint*endpoint,uint32_t sequence_length
){
	uint32_t outstanding=tcp_outstanding_locked(endpoint);
	return outstanding<endpoint->snd_wnd&&
		sequence_length<=endpoint->snd_wnd-outstanding;
}

bool tcp_persist_timeout_expired_locked(
	const tcp_endpoint*endpoint,uint64_t now
){
	return endpoint->persist_active&&endpoint->user_timeout_ms&&
		now>=endpoint->persist_started_ms&&
		now-endpoint->persist_started_ms>=endpoint->user_timeout_ms;
}

uint64_t tcp_persist_clamp_deadline_locked(
	const tcp_endpoint*endpoint,uint64_t now,unsigned delay_ms
){
	uint64_t deadline=delay_ms>UINT64_MAX-now?UINT64_MAX:now+delay_ms;
	uint64_t timeout_deadline;
	if(!endpoint->persist_active||!endpoint->user_timeout_ms)return deadline;
	timeout_deadline=endpoint->user_timeout_ms>UINT64_MAX-endpoint->persist_started_ms?
		UINT64_MAX:endpoint->persist_started_ms+endpoint->user_timeout_ms;
	return MIN(deadline,timeout_deadline);
}

void tcp_persist_stop_locked(tcp_endpoint*endpoint){
	/* The keepalive it held off may be due first. */
	if(endpoint->persist_active&&endpoint->keepalive_deadline)wait_queue_wake(&tcp_timer_wait);
	endpoint->persist_active=false;
	endpoint->persist_probe_pending=false;
	endpoint->persist_started_ms=0;
	endpoint->persist_deadline=0;
	endpoint->persist_rto_ms=TCP_PERSIST_MIN_MS;
	endpoint->persist_probes=0;
	endpoint->persist_backoff=0;
}

void tcp_persist_start_locked(tcp_endpoint*endpoint){
	uint64_t now;
	if(endpoint->persist_active)return;
	now=timer_read_milliseconds();
	endpoint->persist_active=true;
	endpoint->persist_probe_pending=false;
	endpoint->persist_started_ms=now;
	endpoint->persist_rto_ms=TCP_PERSIST_MIN_MS;
	endpoint->persist_probes=0;
	endpoint->persist_backoff=0;
	endpoint->persist_deadline=tcp_persist_clamp_deadline_locked(
		endpoint,now,endpoint->persist_rto_ms
	);
	wait_queue_wake(&tcp_timer_wait);
}

void tcp_persist_probe_locked(tcp_endpoint*endpoint){
	if(!endpoint||!endpoint->persist_active)return;
	if(endpoint->persist_probes<UINT_MAX)endpoint->persist_probes++;
	endpoint->persist_probe_pending=true;
}

bool tcp_persist_probe_result_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now,int error
){
	unsigned delay;
	if(!endpoint||!endpoint->persist_active||!endpoint->persist_probe_pending)
		return false;
	endpoint->persist_probe_pending=false;
	if(error&&tcp_output_error_retryable(error))delay=TCP_RESOURCE_PROBE_MS;
	else{
		if(endpoint->persist_backoff<UINT_MAX)endpoint->persist_backoff++;
		if(endpoint->persist_rto_ms)endpoint->persist_rto_ms=MIN(
			tcp_rto_backoff_locked(endpoint,endpoint->persist_rto_ms),
			TCP_PERSIST_MAX_MS
		);
		else endpoint->persist_rto_ms=TCP_PERSIST_MIN_MS;
		delay=endpoint->persist_rto_ms;
	}
	endpoint->persist_deadline=tcp_persist_clamp_deadline_locked(
		endpoint,now,delay
	);
	if(segment&&segment->queued)segment->deadline=endpoint->persist_deadline;
	return true;
}

bool tcp_keepalive_state_locked(const tcp_endpoint*endpoint){
	return endpoint->state==TCP_ESTABLISHED||endpoint->state==TCP_CLOSE_WAIT||
		(endpoint->state==TCP_FIN_WAIT2&&!endpoint->released);
}

void tcp_keepalive_touch_locked(tcp_endpoint*endpoint,uint64_t now){
	/* It only moves away from here on. */
	if(endpoint->keepalive&&!endpoint->keepalive_deadline)wait_queue_wake(&tcp_timer_wait);
	endpoint->keepalive_probes=0;
	endpoint->keepalive_last_activity_ms=now;
	endpoint->keepalive_deadline=endpoint->keepalive&&
		tcp_keepalive_state_locked(endpoint)?
			now+(uint64_t)endpoint->keepalive_idle*1000U:0;
}

bool tcp_keepalive_probe_result_locked(
	tcp_endpoint*endpoint,uint64_t expected_activity,
	uint64_t expected_deadline,uint64_t now,int error
){
	uint64_t delay;
	if(
		!endpoint||!endpoint->keepalive||
		!tcp_keepalive_state_locked(endpoint)||
		endpoint->keepalive_last_activity_ms!=expected_activity||
		endpoint->keepalive_deadline!=expected_deadline
	)return false;
	if(!error||!tcp_output_error_retryable(error)){
		if(endpoint->keepalive_probes<UINT_MAX)
			endpoint->keepalive_probes++;
		delay=(uint64_t)endpoint->keepalive_interval*1000U;
	}else delay=TCP_RESOURCE_PROBE_MS;
	endpoint->keepalive_deadline=delay>UINT64_MAX-now?
		UINT64_MAX:now+delay;
	return true;
}

void tcp_rtt_sample_locked(tcp_endpoint*endpoint,uint32_t sample_us){
	uint64_t deviation,rto_us;
	if(!sample_us)sample_us=1;
	if(!endpoint->srtt_us){
		endpoint->srtt_us=sample_us;
		endpoint->rttvar_us=MAX(sample_us/2U,1U);
		endpoint->min_rtt_us=sample_us;
	}else{
		deviation=endpoint->srtt_us>sample_us?
			endpoint->srtt_us-sample_us:sample_us-endpoint->srtt_us;
		endpoint->rttvar_us=(uint32_t)MIN(
			((uint64_t)endpoint->rttvar_us*3U+deviation)/4U,
			(uint64_t)UINT32_MAX
		);
		endpoint->srtt_us=(uint32_t)(
			((uint64_t)endpoint->srtt_us*7U+sample_us)/8U
		);
		endpoint->min_rtt_us=MIN(endpoint->min_rtt_us,sample_us);
	}
	rto_us=(uint64_t)endpoint->srtt_us+
		MAX((uint64_t)endpoint->rttvar_us*4U,UINT64_C(1000));
	endpoint->rto_ms=(unsigned)MIN(
		(rto_us+999U)/1000U,(uint64_t)UINT_MAX
	);
	endpoint->rto_ms=MIN(
		MAX(endpoint->rto_ms,endpoint->rto_min_ms),endpoint->rto_max_ms
	);
}

unsigned tcp_retransmit_limit_locked(const tcp_endpoint*endpoint){
	return endpoint->state==TCP_SYN_SENT||endpoint->state==TCP_SYN_RECV?
		endpoint->syn_retries:TCP_DATA_RETRIES;
}

unsigned tcp_retransmit_advance_rto_locked(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment
){
	const list*node;
	unsigned packets=0;
	if(
		endpoint->state==TCP_ESTABLISHED&&endpoint->thin_lto&&
		endpoint->slow_start_threshold!=SIZE_MAX&&
		segment->retries<=TCP_THIN_LINEAR_RETRIES
	){
		for(node=endpoint->retransmit.head;node;node=node->next){
			container_val(queued,node,tcp_tx_segment,node);
			if(queued->transmitted&&++packets>=4U)break;
		}
		if(packets<4U){
			endpoint->rto_backoff=0;
			return MIN(
				MAX(endpoint->rto_ms,endpoint->rto_min_ms),
				endpoint->rto_max_ms
			);
		}
	}
	if(endpoint->rto_backoff<UINT_MAX)endpoint->rto_backoff++;
	return tcp_rto_backoff_locked(endpoint,segment->rto_ms);
}

bool tcp_retransmission_expired_locked(
	const tcp_endpoint*endpoint,const tcp_tx_segment*segment,uint64_t now
){
	if(endpoint->user_timeout_ms)
		return (segment->retries||segment->rto_retry_pending)&&
			now>=segment->transmit_started_ms&&
			now-segment->transmit_started_ms>=endpoint->user_timeout_ms;
	return segment->retries>=tcp_retransmit_limit_locked(endpoint);
}

bool tcp_keepalive_expired_locked(
	const tcp_endpoint*endpoint,uint64_t now
){
	if(!endpoint->keepalive_probes)return false;
	if(endpoint->user_timeout_ms)
		return now>=endpoint->keepalive_last_activity_ms&&
			now-endpoint->keepalive_last_activity_ms>=
				endpoint->user_timeout_ms;
	return endpoint->keepalive_probes>=endpoint->keepalive_count;
}

bool tcp_keepalive_reset_locked(const tcp_endpoint*endpoint,uint64_t now){
	return endpoint&&endpoint->keepalive&&
		tcp_keepalive_state_locked(endpoint)&&
		tcp_keepalive_expired_locked(endpoint,now);
}

uint64_t tcp_fin_wait2_timeout_ms_locked(const tcp_endpoint*endpoint){
	uint64_t seconds,timeout,minimum;
	if(!endpoint||endpoint->linger2<0)return 0;
	seconds=endpoint->linger2?:TCP_FIN_WAIT2_MS/1000U;
	timeout=seconds>UINT64_MAX/1000U?UINT64_MAX:seconds*1000U;
	minimum=(uint64_t)endpoint->rto_ms*4U-endpoint->rto_ms/2U;
	return MAX(timeout,minimum);
}

bool tcp_fin_wait2_reset_locked(const tcp_endpoint*endpoint){
	return endpoint&&endpoint->state==TCP_FIN_WAIT2&&
		endpoint->released&&endpoint->linger2<0;
}

uint8_t tcp_defer_accept_retries(int seconds){
	uint64_t timeout=TCP_DEFER_ACCEPT_TIMEOUT_INIT;
	uint64_t period=timeout;
	uint8_t retries=1;
	if(seconds<=0)return 0;
	while((uint64_t)seconds>period&&retries<UINT8_MAX){
		retries++;
		timeout=MIN(timeout*2U,(uint64_t)TCP_DEFER_ACCEPT_TIMEOUT_MAX);
		period=MIN(period+timeout,(uint64_t)UINT_MAX);
	}
	return retries;
}

unsigned tcp_defer_accept_seconds(uint8_t retries){
	uint64_t timeout=TCP_DEFER_ACCEPT_TIMEOUT_INIT;
	uint64_t period=0;
	if(!retries)return 0;
	period=timeout;
	while(--retries){
		timeout=MIN(timeout*2U,(uint64_t)TCP_DEFER_ACCEPT_TIMEOUT_MAX);
		period=MIN(period+timeout,(uint64_t)UINT_MAX);
	}
	return (unsigned)period;
}

unsigned tcp_port_hash(in_port_t port){
	return ntohs(port)&(TCP_HASH_SIZE-1U);
}

uint32_t tcp_owner_ifindex(const tcp_endpoint*endpoint){
	socket*owner=endpoint?endpoint->owner:NULL;
	return owner?__atomic_load_n(&owner->bound_ifindex,__ATOMIC_ACQUIRE):0;
}

int tcp_ifindex_merge(uint32_t first,uint32_t second,uint32_t*out){
	if(unlikely(!out))RET(EINVAL);
	if(first&&second&&first!=second)RET(EINVAL);
	*out=first?:second;
	return 0;
}

/* endpoint->lock is held by the caller. */
int tcp_endpoint_ifindex_locked(
	const tcp_endpoint*endpoint,uint32_t*out
){
	if(unlikely(!endpoint))RET(EINVAL);
	return tcp_ifindex_merge(
		tcp_owner_ifindex(endpoint),endpoint->bound_ifindex,out
	);
}

bool tcp_address_overlap(
	const inet_address*first,const inet_address*second
){
	if(!first||!second||first->family!=second->family)return false;
	return inet_address_is_any(first)||inet_address_is_any(second)||
		inet_address_equal(first,second);
}

/* A dual-stack wildcard or IPv4-mapped bind also occupies IPv4 space. */
bool tcp_binding_ipv4_address(
	const inet_address*address,bool v6_only,inet_address*ipv4
){
	uint32_t value;
	if(!address)return false;
	if(address->family==AF_INET){
		if(ipv4)*ipv4=*address;
		return true;
	}
	if(address->family!=AF_INET6||v6_only)return false;
	if(inet_address_is_any(address))value=0;
	else if(!inet_address_is_ipv4_mapped(address,&value))return false;
	if(ipv4)inet_address_set_ipv4(ipv4,value);
	return true;
}

bool tcp_binding_ipv6_address(
	const inet_address*address,inet_address*ipv6
){
	if(!address||address->family!=AF_INET6||inet_address_is_ipv4_mapped(address,NULL))return false;
	if(ipv6)*ipv6=*address;
	return true;
}
