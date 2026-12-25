/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * TCP retransmission queue regression tests.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<netinet/in.h>
#include<netinet/tcp.h>
#include<sys/ioctl.h>
#include"../../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "network-selftest"
#include"network-selftest-private.h"

_Static_assert(sizeof(struct tcp_repair_opt)==8,"Linux TCP repair option ABI");
_Static_assert(sizeof(struct tcp_repair_window)==20,"Linux TCP repair window ABI");
_Static_assert(sizeof(struct tcp_md5sig)==216,"Linux TCP MD5 signature ABI");
_Static_assert(offsetof(struct tcp_md5sig,tcpm_key)==136,"Linux TCP MD5 key offset");
_Static_assert(sizeof(struct tcp_diag_md5sig)==100,"Linux TCP diagnostic MD5 ABI");
_Static_assert(sizeof(struct tcp_ao_add)==288,"Linux TCP-AO add-key ABI");
_Static_assert(offsetof(struct tcp_ao_add,key)==208,"Linux TCP-AO add-key data offset");
_Static_assert(sizeof(struct tcp_ao_del)==144,"Linux TCP-AO delete-key ABI");
_Static_assert(offsetof(struct tcp_ao_del,keyflags)==143,"Linux TCP-AO delete-key flags offset");
_Static_assert(sizeof(struct tcp_ao_info_opt)==48,"Linux TCP-AO info ABI");
_Static_assert(offsetof(struct tcp_ao_info_opt,pkt_good)==8,"Linux TCP-AO info counter offset");
_Static_assert(sizeof(struct tcp_ao_getsockopt)==304,"Linux TCP-AO key-list ABI");
_Static_assert(offsetof(struct tcp_ao_getsockopt,ifindex)==284,"Linux TCP-AO key-list ifindex offset");
_Static_assert(sizeof(struct tcp_ao_repair)==16,"Linux TCP-AO repair ABI");
_Static_assert(sizeof(struct tcp_zerocopy_receive)==64,"Linux TCP zerocopy receive ABI");
_Static_assert(offsetof(struct tcp_zerocopy_receive,msg_control)==40,"Linux TCP zerocopy control offset");

static tcp_rx_chunk*network_selftest_tcp_chunk(
	const uint8_t*data,size_t length
){
	tcp_rx_chunk*chunk;
	if(unlikely(!data||!length||length>SIZE_MAX-sizeof(*chunk)))return NULL;
	chunk=malloc(sizeof(*chunk)+length);
	if(unlikely(!chunk))return NULL;
	memzero(chunk,sizeof(*chunk));
	chunk->charge=sizeof(*chunk)+length;
	chunk->length=length;
	memcpy(chunk->data,data,length);
	return chunk;
}

int network_selftest_tcp(void){
	static const uint8_t payload[64]={
		0x54,0x43,0x50,0x20,0x70,0x61,0x72,0x74,
		0x69,0x61,0x6c,0x20,0x41,0x43,0x4b,
	};
	static const uint8_t excessive_scale[]={
		TCPOPT_WINDOW,TCPOLEN_WINDOW,UINT8_MAX,
	};
	static const uint8_t sack_permitted[]={
		TCPOPT_SACK_PERMITTED,TCPOLEN_SACK_PERMITTED,
	};
	const uint32_t sequence=UINT32_MAX-31U;
	const uint32_t syn_sequence=UINT32_C(0x10203040);
	const uint32_t acknowledgement=UINT32_C(0x50607080);
	tcp_endpoint*endpoint=NULL;
	tcp_endpoint*reassembly=NULL;
	tcp_endpoint*scoreboard=NULL;
	tcp_endpoint*reordering=NULL;
	tcp_tx_segment*segment=NULL,*syn_segment=NULL,*wrap_segment=NULL;
	tcp_tx_segment*fin_segment=NULL,*copy=NULL;
	tcp_tx_segment*scaled_syn=NULL,*message_segment=NULL,*sack_segment=NULL;
	tcp_tx_segment*urgent_segment=NULL;
	socket owner={.domain=AF_INET,.type=SOCK_STREAM,.protocol=IPPROTO_TCP};
	socket_iovec transmit_iov[]={
		{.base=(uintn_t)payload,.length=19},
		{.base=(uintn_t)(payload+19),.length=sizeof(payload)-19},
	};
	socket_message transmit_message={
		.iov=transmit_iov,
		.iov_count=ARRAY_SIZE(transmit_iov),
		.length=sizeof(payload),
	};
	struct tcp_info info;
	socket_buffer option;
	socklen_t option_length;
	list_queue retired=list_queue_initiator;
	inet_flow flow={0},snapshot_flow={0};
	uint8_t hop_limit=0;
	bool dont_route=true;
	int failed=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)

	inet_address_set_ipv4(&flow.local.address,htonl(UINT32_C(0xc0000201)));
	inet_address_set_ipv4(&flow.remote.address,htonl(UINT32_C(0xc0000202)));
	flow.local.port=htons(42001);
	flow.remote.port=htons(42002);
	endpoint=tcp_endpoint_new(NULL,AF_INET);
	check(endpoint!=NULL,"allocate a TCP partial-ACK endpoint");
	if(!endpoint)goto done;
	owner.private=endpoint;
	endpoint->owner=&owner;
	spinlock_init(&owner.lock);
	spinlock_lock(&endpoint->lock);
	endpoint->state=TCP_LISTEN;
	endpoint->accept_count=7;
	endpoint->backlog=23;
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		info.tcpi_state==TCP_LISTEN&&info.tcpi_unacked==7&&
		info.tcpi_sacked==23&&info.tcpi_snd_cwnd&&info.tcpi_reordering==3,
		"report Linux TCP_INFO aliases for a listening socket"
	);
	check(
		info.tcpi_pacing_rate==UINT64_MAX&&
		info.tcpi_max_pacing_rate==UINT64_MAX,
		"report unlimited TCP pacing when no pacing policy is active"
	);
	endpoint->state=TCP_CLOSE;
	endpoint->accept_count=0;
	endpoint->backlog=0;
	{
		size_t mss=tcp_effective_mss_locked(endpoint);
		check(
			tcp_send_cork_locked(endpoint,MSG_MORE,mss-1U,mss,false)&&
			!tcp_send_cork_locked(endpoint,MSG_MORE,mss,mss,false)&&
			tcp_send_cork_locked(endpoint,MSG_MORE,mss,mss,true)&&
			!tcp_send_cork_locked(endpoint,0,mss-1U,mss,true),
			"cork only a partial MSG_MORE tail and preserve pending order"
		);
		endpoint->cork=true;
		check(
			tcp_send_cork_locked(endpoint,0,mss-1U,mss,false)&&
			!tcp_send_cork_locked(endpoint,0,mss,mss,false)&&
			tcp_send_cork_locked(endpoint,0,mss,mss,true),
			"send full TCP_CORK segments until a partial tail is pending"
		);
		endpoint->cork=false;
	}
	endpoint->state=TCP_ESTABLISHED;
	endpoint->local_mss=1460;
	tcp_receive_mss_reset_locked(endpoint);
	tcp_receive_mss_update_locked(endpoint,320,TH_ACK|TH_PUSH);
	tcp_receive_mss_update_locked(endpoint,320,TH_ACK);
	check(
		endpoint->receive_mss==TCP_MSS_DEFAULT,
		"retain the receive MSS after one small non-remnant segment"
	);
	tcp_receive_mss_update_locked(endpoint,320,TH_ACK);
	tcp_receive_mss_update_locked(endpoint,1200,TH_ACK);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->receive_mss==1200&&info.tcpi_rcv_mss==1200,
		"report the measured peer data-segment MSS through TCP_INFO"
	);
	endpoint->rcv_nxt=1000;
	endpoint->receive_limit=100;
	tcp_receive_rtt_reset_locked(endpoint);
	tcp_receive_rtt_measure_locked(endpoint,100);
	{
		/*
		 * The armed sequence advances by the window the peer is actually
		 * told about, which is the receive limit less the per-chunk
		 * bookkeeping, so it cannot be spelled out as a constant here.
		 */
		uint32_t armed=endpoint->receive_rtt_sequence;
		check(
			armed>endpoint->rcv_nxt&&armed<=endpoint->rcv_nxt+endpoint->receive_limit,
			"arm the receive RTT probe one advertised window ahead"
		);
		endpoint->rcv_nxt=armed-1U;
		tcp_receive_rtt_measure_locked(endpoint,105);
		check(
			!endpoint->receive_rtt_us&&endpoint->receive_rtt_sequence==armed,
			"wait for a receive-window advance before sampling TCP receive RTT"
		);
	}
	endpoint->rcv_nxt=1100;
	tcp_receive_rtt_measure_locked(endpoint,110);
	endpoint->rcv_nxt=1200;
	tcp_receive_rtt_measure_locked(endpoint,130);
	endpoint->rcv_nxt=1300;
	tcp_receive_rtt_measure_locked(endpoint,135);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->receive_rtt_us==5000&&info.tcpi_rcv_rtt==5000,
		"report the minimum window-derived receive RTT through TCP_INFO"
	);
	endpoint->rcv_nxt=0;
	endpoint->receive_limit=TCP_RECEIVE_BUFFER;
	tcp_receive_rtt_reset_locked(endpoint);
	{
		tcp_endpoint*rate=tcp_endpoint_new(NULL,AF_INET);
		tcp_tx_segment*rate_segments[4]={
			tcp_segment_new(&flow,2000,acknowledgement,TH_ACK,4096,0,payload,8),
			tcp_segment_new(&flow,2008,acknowledgement,TH_ACK,4096,0,payload+8,8),
			tcp_segment_new(&flow,2016,acknowledgement,TH_ACK,4096,0,payload+16,8),
			tcp_segment_new(&flow,2024,acknowledgement,TH_ACK,4096,0,payload+24,8),
		};
		check(
			rate&&rate_segments[0]&&rate_segments[1]&&
				rate_segments[2]&&rate_segments[3],
			"allocate TCP delivery-rate sampling state"
		);
		if(
			rate&&rate_segments[0]&&rate_segments[1]&&
			rate_segments[2]&&rate_segments[3]
		){
			spinlock_lock(&rate->lock);
			rate->state=TCP_ESTABLISHED;
			rate->local_mss=1000;
			rate->peer_mss=1000;
			rate_segments[0]->rate_snapshot_valid=true;
			rate_segments[0]->rate_first_tx_ms=100;
			rate_segments[0]->rate_delivered_ms=100;
			rate_segments[0]->rate_transmit_ms=105;
			tcp_segment_delivered_time_locked(rate,rate_segments[0],120);
			check(
				rate->rate_delivered==1&&rate->rate_interval_us==20000&&
				tcp_delivery_rate_locked(rate)==50000,
				"derive TCP delivery rate from the longer ACK interval"
			);
			rate_segments[1]->rate_snapshot_valid=true;
			rate_segments[1]->rate_app_limited=true;
			rate_segments[1]->rate_prior_delivered=1;
			rate_segments[1]->rate_first_tx_ms=120;
			rate_segments[1]->rate_delivered_ms=120;
			rate_segments[1]->rate_transmit_ms=125;
			tcp_segment_delivered_time_locked(rate,rate_segments[1],160);
			check(
				rate->rate_delivered==1&&rate->rate_interval_us==20000&&
				!rate->rate_app_limited,
				"reject a slower application-limited TCP rate sample"
			);
			rate_segments[2]->rate_snapshot_valid=true;
			rate_segments[2]->rate_app_limited=true;
			rate_segments[2]->rate_prior_delivered=2;
			rate_segments[2]->rate_first_tx_ms=160;
			rate_segments[2]->rate_delivered_ms=160;
			rate_segments[2]->rate_transmit_ms=165;
			tcp_segment_delivered_time_locked(rate,rate_segments[2],170);
			tcp_info_snapshot_locked(rate,&info);
			check(
				rate->rate_delivered==1&&rate->rate_interval_us==10000&&
				info.tcpi_delivery_rate==100000&&
				info.tcpi_delivery_rate_app_limited&&info.tcpi_delivered==3,
				"accept and report a faster application-limited TCP rate sample"
			);
			rate_segments[3]->transmitted=true;
			rate_segments[3]->transmit_started_ms=150;
			rate_segments[3]->rate_transmit_ms=175;
			tcp_rate_segment_sent_time_locked(rate,rate_segments[3],200,false);
			check(
				rate_segments[3]->transmit_started_ms==150&&
					rate_segments[3]->rate_transmit_ms==200&&
					rate_segments[3]->rate_prior_delivered==3,
				"refresh a retransmitted TCP rate snapshot without moving the original send time"
			);
			tcp_segment_delivered_time_locked(rate,rate_segments[3],240);
			check(
				rate->rate_delivered==1&&rate->rate_interval_us==70000&&
					tcp_delivery_rate_locked(rate)==14285,
				"sample TCP delivery from the successful retransmission timestamp"
			);
			spinlock_unlock(&rate->lock);
		}
		for(size_t i=0;i<ARRAY_SIZE(rate_segments);i++)
			if(rate_segments[i])tcp_tx_put(rate_segments[i]);
		if(rate)tcp_endpoint_put(rate);
	}
	{
		tcp_endpoint*limited=tcp_endpoint_new(NULL,AF_INET);
		tcp_tx_segment*limited_segments[4]={
			tcp_segment_new(&flow,3000,acknowledgement,TH_ACK,4096,0,payload,8),
			tcp_segment_new(&flow,3008,acknowledgement,TH_ACK,4096,0,payload+8,8),
			tcp_segment_new(&flow,3016,acknowledgement,TH_ACK,4096,0,payload+16,8),
			tcp_segment_new(&flow,3024,acknowledgement,TH_ACK,4096,0,payload+24,8),
		};
		check(
			limited&&limited_segments[0]&&limited_segments[1]&&
				limited_segments[2]&&limited_segments[3],
			"allocate TCP application-limited sampling state"
		);
		if(
			limited&&limited_segments[0]&&limited_segments[1]&&
			limited_segments[2]&&limited_segments[3]
		){
			spinlock_lock(&limited->lock);
			limited->state=TCP_ESTABLISHED;
			limited->local_mss=1000;
			limited->peer_mss=1000;
			tcp_rate_segment_sent_time_locked(limited,limited_segments[0],100,false);
			check(
				limited_segments[0]->rate_app_limited,
				"mark the initial TCP delivery sample application-limited"
			);
			tcp_segment_delivered_time_locked(limited,limited_segments[0],110);
			limited->snd_una=4000;
			limited->snd_nxt=4500;
			limited->congestion_window=2000;
			limited->snd_wnd=2000;
			tcp_rate_check_app_limited_locked(limited);
			tcp_rate_segment_sent_time_locked(limited,limited_segments[1],120,false);
			check(
				limited->rate_app_limited_active&&
					limited->rate_app_limited_until==2&&
					limited_segments[1]->rate_app_limited,
				"carry a TCP application-limited marker across its flight"
			);
			tcp_segment_delivered_time_locked(limited,limited_segments[1],130);
			tcp_rate_segment_sent_time_locked(limited,limited_segments[2],140,false);
			check(
				limited->rate_app_limited_active&&
					limited_segments[2]->rate_app_limited,
				"retain a TCP application-limited marker at its delivery boundary"
			);
			tcp_segment_delivered_time_locked(limited,limited_segments[2],150);
			tcp_rate_segment_sent_time_locked(limited,limited_segments[3],160,false);
			check(
				!limited->rate_app_limited_active&&
					!limited_segments[3]->rate_app_limited,
				"clear a TCP application-limited marker after its flight"
			);
			spinlock_unlock(&limited->lock);
		}
		for(size_t i=0;i<ARRAY_SIZE(limited_segments);i++)
			if(limited_segments[i])tcp_tx_put(limited_segments[i]);
		if(limited)tcp_endpoint_put(limited);
	}
	endpoint->local_mss=100;
	tcp_receive_mss_reset_locked(endpoint);
	endpoint->peer_mss=100;
	endpoint->send_limit=10000;
	endpoint->congestion_window=1000;
	endpoint->slow_start_threshold=2000;
	endpoint->congestion_acked=0;
	tcp_congestion_ack_locked(endpoint,200);
	check(
		endpoint->congestion_window==1200&&!endpoint->congestion_acked,
		"grow the TCP slow-start window for both segments of a delayed ACK"
	);
	endpoint->congestion_window=1000;
	endpoint->congestion_acked=0;
	tcp_congestion_ack_locked(endpoint,400);
	check(
		endpoint->congestion_window==1200&&!endpoint->congestion_acked,
		"bound TCP stretch-ACK slow-start growth to two segments"
	);
	endpoint->congestion_window=1000;
	endpoint->slow_start_threshold=1100;
	endpoint->congestion_acked=0;
	tcp_congestion_ack_locked(endpoint,200);
	check(
		endpoint->congestion_window==1100&&endpoint->congestion_acked==100,
		"carry TCP slow-start ACK credit across the threshold"
	);
	endpoint->congestion_window=400;
	endpoint->slow_start_threshold=400;
	endpoint->congestion_acked=50;
	tcp_congestion_ack_locked(endpoint,1150);
	check(
		endpoint->congestion_window==700&&!endpoint->congestion_acked,
		"apply every complete TCP additive-increase credit"
	);
	endpoint->congestion_window=400;
	endpoint->congestion_acked=350;
	tcp_congestion_ack_locked(endpoint,100);
	check(
		endpoint->congestion_window==500&&endpoint->congestion_acked==50,
		"preserve partial TCP additive-increase credit"
	);
	endpoint->send_limit=550;
	endpoint->congestion_window=400;
	endpoint->congestion_acked=0;
	tcp_congestion_ack_locked(endpoint,800);
	check(
		endpoint->congestion_window==550&&!endpoint->congestion_acked,
		"clamp batched TCP congestion growth to the send limit"
	);
	{
		tcp_rx_chunk reset_sack={.sequence=1200,.length=8};
		endpoint->rcv_nxt=1000;
		endpoint->state=TCP_ESTABLISHED;
		endpoint->sack_enabled=false;
		check(
			tcp_reset_acceptable_locked(endpoint,1000)&&
			!tcp_reset_acceptable_locked(endpoint,999),
			"accept only an exact synchronized TCP reset sequence"
		);
		endpoint->rcv_nxt=0;
		endpoint->state=TCP_CLOSE_WAIT;
		check(
			tcp_reset_acceptable_locked(endpoint,UINT32_MAX),
			"accept a FIN-adjacent TCP reset in a closing state"
		);
		endpoint->rcv_nxt=1000;
		endpoint->state=TCP_ESTABLISHED;
		endpoint->sack_enabled=true;
		list_queue_push(&endpoint->out_of_order,&reset_sack.node);
		check(
			tcp_reset_acceptable_locked(endpoint,1208)&&
			!tcp_reset_acceptable_locked(endpoint,1207),
			"accept a TCP reset at the rightmost SACK boundary"
		);
		(void)list_queue_pop(&endpoint->out_of_order);
		endpoint->rcv_nxt=0;
		endpoint->sack_enabled=false;
	}
	endpoint->send_limit=TCP_SEND_BUFFER;
	endpoint->local_mss=endpoint->path_mss;
	endpoint->peer_mss=endpoint->local_mss;
	endpoint->state=TCP_CLOSE;
	tcp_congestion_reset_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_info_elapsed_ms(105,100)==5&&
		tcp_info_elapsed_ms(100,105)==0&&
		tcp_info_elapsed_ms(UINT64_MAX,0)==UINT32_MAX,
		"report bounded TCP activity ages in milliseconds"
	);
	spinlock_lock(&endpoint->lock);
	endpoint->last_data_sent_ms=UINT64_MAX;
	endpoint->last_data_received_ms=UINT64_MAX;
	endpoint->last_ack_received_ms=UINT64_MAX;
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		!info.tcpi_last_data_sent&&!info.tcpi_last_data_recv&&
		!info.tcpi_last_ack_recv&&!info.tcpi_last_ack_sent,
		"report zero TCP_INFO activity ages before their clocks"
	);
	spinlock_unlock(&endpoint->lock);
	spinlock_lock(&endpoint->lock);
	endpoint->duplicate_acks=1;
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		info.tcpi_ca_state==TCP_CA_Disorder,
		"report duplicate-ACK TCP congestion disorder"
	);
	endpoint->fast_recovery=true;
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		info.tcpi_ca_state==TCP_CA_Recovery,
		"report TCP fast recovery congestion state"
	);
	endpoint->fast_recovery=false;
	endpoint->duplicate_acks=0;
	tcp_rto_account_locked(endpoint,100);
	tcp_rto_account_locked(endpoint,250);
	endpoint->rto_backoff=3;
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->total_rto==2&&endpoint->total_rto_recoveries==1&&
		endpoint->rto_recovery_active&&tcp_rto_time_locked(endpoint,400)==300&&
		info.tcpi_ca_state==TCP_CA_Loss&&info.tcpi_backoff==3,
		"count repeated TCP RTO events in one recovery interval"
	);
	tcp_rto_recovery_finish_locked(endpoint,500);
	tcp_rto_account_locked(endpoint,600);
	tcp_rto_recovery_finish_locked(endpoint,900);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		info.tcpi_total_rto==3&&info.tcpi_total_rto_recoveries==2&&
		info.tcpi_total_rto_time==700&&!endpoint->rto_recovery_active&&
		info.tcpi_ca_state==TCP_CA_Open&&!info.tcpi_backoff,
		"report completed TCP RTO recovery time through TCP_INFO"
	);
	endpoint->total_rto=0;
	endpoint->total_rto_recoveries=0;
	endpoint->total_rto_time_ms=0;
	endpoint->user_timeout_ms=5;
	tcp_persist_start_locked(endpoint);
	tcp_persist_probe_locked(endpoint);
	(void)tcp_persist_probe_result_locked(
		endpoint,NULL,endpoint->persist_started_ms,0
	);
	tcp_persist_probe_locked(endpoint);
	(void)tcp_persist_probe_result_locked(
		endpoint,NULL,endpoint->persist_started_ms,0
	);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->persist_active&&endpoint->persist_probes==2&&
		endpoint->persist_backoff==2&&!endpoint->persist_probe_pending&&
		endpoint->persist_deadline==endpoint->persist_started_ms+5U&&
		info.tcpi_probes==2&&info.tcpi_backoff==2,
		"report unanswered TCP zero-window probes through TCP_INFO"
	);
	tcp_persist_stop_locked(endpoint);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		!endpoint->persist_active&&!endpoint->persist_started_ms&&
		!endpoint->persist_probes&&!endpoint->persist_backoff&&
		!endpoint->persist_probe_pending&&
		!info.tcpi_probes&&!info.tcpi_backoff,
		"clear TCP zero-window probe accounting when persistence stops"
	);
	endpoint->user_timeout_ms=0;
	tcp_persist_start_locked(endpoint);
	tcp_persist_probe_locked(endpoint);
	check(
		tcp_persist_probe_result_locked(
			endpoint,NULL,endpoint->persist_started_ms+1U,ENOBUFS
		),
		"commit a locally blocked TCP zero-window probe result"
	);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->persist_probes==1&&!endpoint->persist_backoff&&
		endpoint->persist_rto_ms==TCP_PERSIST_MIN_MS&&
		endpoint->persist_deadline==
			endpoint->persist_started_ms+1U+TCP_RESOURCE_PROBE_MS&&
		info.tcpi_probes==1&&!info.tcpi_backoff,
		"retry a locally blocked TCP zero-window probe without backoff"
	);
	tcp_persist_probe_locked(endpoint);
	check(
		tcp_persist_probe_result_locked(
			endpoint,NULL,endpoint->persist_deadline,0
		)&&endpoint->persist_probes==2&&endpoint->persist_backoff==1&&
		endpoint->persist_rto_ms==2U*TCP_PERSIST_MIN_MS,
		"advance TCP zero-window backoff after transmitted output"
	);
	tcp_persist_probe_locked(endpoint);
	tcp_persist_stop_locked(endpoint);
	check(
		!tcp_persist_probe_result_locked(endpoint,NULL,UINT64_MAX,0),
		"discard a stale TCP zero-window probe result"
	);
	endpoint->persist_active=true;
	endpoint->persist_started_ms=1000;
	endpoint->user_timeout_ms=2500;
	check(
		!tcp_persist_timeout_expired_locked(endpoint,3499)&&
		tcp_persist_timeout_expired_locked(endpoint,3500),
		"apply TCP_USER_TIMEOUT at the exact zero-window boundary"
	);
	check(
		tcp_persist_clamp_deadline_locked(endpoint,1200,100)==1300&&
		tcp_persist_clamp_deadline_locked(endpoint,1200,4000)==3500,
		"clamp TCP zero-window probe deadlines to TCP_USER_TIMEOUT"
	);
	tcp_persist_stop_locked(endpoint);
	check(
		!tcp_persist_timeout_expired_locked(endpoint,UINT64_MAX),
		"reset TCP_USER_TIMEOUT persistence state when the window reopens"
	);
	spinlock_unlock(&endpoint->lock);
	spinlock_lock(&endpoint->lock);
	endpoint->send_waiters=1;
	endpoint->send_bytes=endpoint->send_limit;
	tcp_chrono_refresh_locked(endpoint,100);
	endpoint->send_bytes=0;
	endpoint->snd_wnd=0;
	tcp_chrono_refresh_locked(endpoint,200);
	endpoint->send_waiters=0;
	tcp_chrono_refresh_locked(endpoint,350);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->chrono_type==TCP_CHRONO_UNSPEC&&
		info.tcpi_busy_time==250000&&
		info.tcpi_rwnd_limited==150000&&
		info.tcpi_sndbuf_limited==100000,
		"report mutually exclusive TCP sender limitation times"
	);
	memzero(endpoint->chrono_time_ms,sizeof(endpoint->chrono_time_ms));
	endpoint->snd_wnd=TCP_MAXWIN;
	spinlock_unlock(&endpoint->lock);
	owner.receive_lowat=7;
	check(
		tcp_receive_target(&owner,20,false)==7&&
		tcp_receive_target(&owner,3,false)==3&&
		tcp_receive_target(&owner,20,true)==20,
		"apply the TCP receive low-water mark without overriding MSG_WAITALL"
	);
	owner.receive_lowat=1;
	spinlock_lock(&endpoint->lock);
	{
		uint16_t current=tcp_receive_window_locked(endpoint);
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
		check(
			current>=4&&
			!tcp_receive_window_update_locked(
				endpoint,(uint16_t)(current/2U+1U)
			),
			"defer an insignificant TCP receive-window update"
		);
		check(
			tcp_receive_window_update_locked(endpoint,current/2U),
			"send a doubled TCP receive-window update"
		);
		check(
			tcp_receive_window_update_locked(endpoint,0),
			"send a reopened TCP receive-window update"
		);
		endpoint->ack_pending=true;
		endpoint->ack_deadline=123;
		check(
			tcp_receive_window_update_locked(endpoint,current)&&
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"fold a pending TCP acknowledgement into receive cleanup"
		);
	}
	spinlock_unlock(&endpoint->lock);
	{
		int value=3;
		int inq=-1;
		unsigned backed_off,delayed_ack;
		bool immediate,linger_set,lifetime_valid,reset_required;
		uint8_t control[CMSG_SPACE(sizeof(inq))]={0};
		struct cmsghdr control_header;
		struct linger linger={.l_onoff=1,.l_linger=2};
		char ulp_name[]="tls";
		uint8_t pmtu_byte=IP_PMTUDISC_DO;
		uint8_t tos_byte=0xab;
		uint8_t hop_byte=42;
		socket_buffer pmtu_option={
			.address=(uintn_t)&pmtu_byte,
			.length=sizeof(pmtu_byte),
		};
		socket_buffer tos_option={
			.address=(uintn_t)&tos_byte,
			.length=sizeof(tos_byte),
		};
		socket_buffer hop_option={
			.address=(uintn_t)&hop_byte,
			.length=sizeof(hop_byte),
		};
		socket_message receive_message={
			.control={.address=(uintn_t)control,.length=sizeof(control)},
		};
		size_t received=SIZE_MAX;
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_TOS,&option)==0&&
			endpoint->tos==0xfc&&endpoint->flow.tos==0xfc,
			"truncate TCP IP_TOS and reserve the ECN bits"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(&owner,SOL_IP,IP_TOS,&option,&option_length)==0&&
			value==0xfc&&option_length==sizeof(value),
			"read the normalized TCP IP_TOS value"
		);
		value=0;
		check(tcp_setsockopt(&owner,SOL_IP,IP_TOS,&option)==0,"reset TCP IP_TOS");
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_TOS,&tos_option)==0&&
			endpoint->tos==0xa8&&endpoint->flow.tos==0xa8,
			"accept a one-byte TCP IP_TOS option"
		);
		tos_option.length=0;
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_TOS,&tos_option)==0&&
			!endpoint->tos&&!endpoint->flow.tos,
			"treat a zero-length TCP IP_TOS option as zero"
		);
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_MTU_DISCOVER,&pmtu_option)==0&&
			endpoint->pmtudisc==IP_PMTUDISC_DO&&endpoint->flow.pmtudisc==IP_PMTUDISC_DO,
			"accept a one-byte TCP IPv4 PMTU policy"
		);
		pmtu_option.length=0;
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_MTU_DISCOVER,&pmtu_option)==0&&
			endpoint->pmtudisc==IP_PMTUDISC_DONT&&endpoint->flow.pmtudisc==IP_PMTUDISC_DONT,
			"treat a zero-length TCP IPv4 PMTU policy as zero"
		);
		value=IP_PMTUDISC_WANT;
		check(
			tcp_setsockopt(&owner,SOL_IP,IP_MTU_DISCOVER,&option)==0&&
			endpoint->pmtudisc==IP_PMTUDISC_WANT&&endpoint->flow.pmtudisc==IP_PMTUDISC_WANT,
			"restore the default TCP IPv4 PMTU policy"
		);
		owner.domain=AF_INET6;
		{
			uint8_t previous=endpoint->hop_limit;
			check(
				tcp_setsockopt(&owner,SOL_IPV6,IPV6_UNICAST_HOPS,&hop_option)==EINVAL&&
				endpoint->hop_limit==previous,
				"reject a short TCP IPv6 unicast hop limit"
			);
		}
		value=42;
		check(
			tcp_setsockopt(&owner,SOL_IPV6,IPV6_UNICAST_HOPS,&option)==0&&
			endpoint->hop_limit==42,
			"set a full-width TCP IPv6 unicast hop limit"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_IPV6,IPV6_UNICAST_HOPS,&option)==0&&
			endpoint->hop_limit==64,
			"restore the default TCP IPv6 unicast hop limit"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_IPV6,IPV6_TCLASS,&option)==0&&
			!endpoint->traffic_class&&!endpoint->flow.traffic_class,
			"reset TCP IPv6 traffic class with the RFC 3542 sentinel"
		);
		value=0xff;
		check(
			tcp_setsockopt(&owner,SOL_IPV6,IPV6_TCLASS,&option)==0&&
			endpoint->traffic_class==0xfc&&endpoint->flow.traffic_class==0xfc,
			"reserve the TCP IPv6 ECN traffic-class bits"
		);
		value=-2;
		check(
			tcp_setsockopt(&owner,SOL_IPV6,IPV6_TCLASS,&option)==EINVAL&&
			endpoint->traffic_class==0xfc,
			"reject an IPv6 traffic class below the reset sentinel"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(&owner,SOL_IPV6,IPV6_TCLASS,&option,&option_length)==0&&
			value==0xfc&&option_length==sizeof(value),
			"read the normalized TCP IPv6 traffic class"
		);
		owner.domain=AF_INET;
		value=0;
		check(tcp_setsockopt(&owner,SOL_IP,IP_TOS,&option)==0,"restore the TCP IPv4 output class");
		value=3;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_SYNCNT,&option)==0&&
			endpoint->syn_retries==3,
			"set the per-socket TCP SYN retry limit"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_SYNCNT,&option,&option_length
			)==0&&value==3&&option_length==sizeof(value),
			"read the per-socket TCP SYN retry limit"
		);
		value=TCP_RECEIVE_BUFFER/2U;
		check(
			tcp_setsockopt(&owner,SOL_SOCKET,SO_RCVBUF,&option)==0&&
			endpoint->receive_limit==TCP_RECEIVE_BUFFER&&
			endpoint->window_clamp==TCP_RECEIVE_BUFFER/2U,
			"derive the TCP receive window clamp from the user buffer"
		);
		endpoint->window_clamp=0;
		{
			uint64_t generation=endpoint->write_wait.generation;
			value=16384;
			check(
				tcp_setsockopt(&owner,SOL_SOCKET,SO_SNDBUF,&option)==0&&
				endpoint->write_wait.generation==generation+1U,
				"wake TCP senders after changing the send buffer"
			);
		}
		{
			uint64_t enable_before,enable_after,enable_deadline;
			uint64_t now=timer_read_milliseconds();
			uint64_t last_activity=now>=5000U?now-5000U:0;
			endpoint->state=TCP_ESTABLISHED;
			endpoint->keepalive=false;
			endpoint->keepalive_idle=10;
			endpoint->keepalive_probes=2;
			endpoint->keepalive_last_activity_ms=last_activity;
			value=1;
			enable_before=timer_read_milliseconds();
			check(
				tcp_setsockopt(&owner,SOL_SOCKET,SO_KEEPALIVE,&option)==0&&
				endpoint->keepalive,
				"enable TCP keepalive"
			);
			enable_after=timer_read_milliseconds();
			enable_deadline=endpoint->keepalive_deadline;
			check(
				enable_deadline>=enable_before+10000U&&
				enable_deadline<=enable_after+10000U&&
				endpoint->keepalive_last_activity_ms==last_activity&&
				endpoint->keepalive_probes==2,
				"schedule a full idle period when enabling TCP keepalive"
			);
			check(
				tcp_setsockopt(&owner,SOL_SOCKET,SO_KEEPALIVE,&option)==0&&
				endpoint->keepalive_deadline==enable_deadline&&
				endpoint->keepalive_last_activity_ms==last_activity&&
				endpoint->keepalive_probes==2,
				"leave active TCP keepalive timing unchanged when reenabled"
			);
			value=0;
			check(
				tcp_setsockopt(&owner,SOL_SOCKET,SO_KEEPALIVE,&option)==0&&
				!endpoint->keepalive&&!endpoint->keepalive_deadline&&
				endpoint->keepalive_last_activity_ms==last_activity&&
				endpoint->keepalive_probes==2,
				"disable TCP keepalive without replacing activity state"
			);
			endpoint->keepalive=true;
			value=10;
			check(
				tcp_setsockopt(&owner,SOL_TCP,TCP_KEEPIDLE,&option)==0&&
				endpoint->keepalive_idle==10&&
				endpoint->keepalive_last_activity_ms==last_activity&&
				endpoint->keepalive_probes==2&&
				endpoint->keepalive_deadline==last_activity+10000U,
				"preserve elapsed idle time when changing TCP_KEEPIDLE"
			);
			endpoint->state=TCP_CLOSE;
			endpoint->keepalive=false;
			endpoint->keepalive_deadline=0;
			endpoint->keepalive_probes=0;
		}
		value=32768;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_WINDOW_CLAMP,&option)==0&&
			endpoint->window_clamp==32768&&
			tcp_receive_window_locked(endpoint)<=32768,
			"bound the advertised TCP receive window"
		);
		spinlock_lock(&endpoint->lock);
		tcp_info_snapshot_locked(endpoint,&info);
		spinlock_unlock(&endpoint->lock);
		check(
			info.tcpi_rcv_ssthresh==32768&&info.tcpi_rcv_space==32768,
			"report the clamped TCP receive space"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_WINDOW_CLAMP,&option,&option_length
			)==0&&value==32768&&option_length==sizeof(value),
			"read the TCP receive window clamp"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_WINDOW_CLAMP,&option)==0&&
			endpoint->window_clamp==TCP_WINDOW_CLAMP_MIN&&
			tcp_receive_window_locked(endpoint)<=TCP_WINDOW_CLAMP_MIN,
			"clamp a negative TCP receive window to the Linux minimum"
		);
		endpoint->state=TCP_ESTABLISHED;
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_WINDOW_CLAMP,&option)==EINVAL&&
			endpoint->window_clamp==TCP_WINDOW_CLAMP_MIN,
			"reject clearing the receive window clamp after connect"
		);
		endpoint->state=TCP_CLOSE;
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_WINDOW_CLAMP,&option)==0&&
			endpoint->window_clamp==0,
			"restore the automatic TCP receive window"
		);
		option=(socket_buffer){
			.address=(uintn_t)&linger,
			.length=sizeof(linger),
		};
		check(
			socket_setsockopt(&owner,SOL_SOCKET,SO_LINGER,&option)==0&&
			owner.linger_on&&owner.linger_ms==2000,
			"set generic SO_LINGER state"
		);
		memzero(&linger,sizeof(linger));
		option_length=sizeof(linger);
		check(
			socket_getsockopt(
				&owner,SOL_SOCKET,SO_LINGER,&option,&option_length
			)==0&&linger.l_onoff==1&&linger.l_linger==2&&
			option_length==sizeof(linger),
			"read generic SO_LINGER state"
		);
		value=2500;
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_USER_TIMEOUT,&option)==0&&
			endpoint->user_timeout_ms==2500,
			"set the TCP user timeout in milliseconds"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_USER_TIMEOUT,&option,&option_length
			)==0&&value==2500&&option_length==sizeof(value),
			"read the TCP user timeout in milliseconds"
		);
		check(
			endpoint->rto_max_ms==TCP_RTO_MAX_DEFAULT_MS,
			"initialize the Linux TCP retransmission timeout ceiling"
		);
		value=2000;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MAX_MS,&option)==0&&
			endpoint->rto_max_ms==2000,
			"set the per-socket TCP retransmission timeout ceiling"
		);
		spinlock_lock(&endpoint->lock);
		backed_off=tcp_rto_backoff_locked(endpoint,1500);
		spinlock_unlock(&endpoint->lock);
		check(
			backed_off==2000,
			"enforce the per-socket TCP retransmission timeout ceiling"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_RTO_MAX_MS,&option,&option_length
			)==0&&value==2000&&option_length==sizeof(value),
			"read the TCP retransmission timeout ceiling"
		);
		value=(int)TCP_RTO_MAX_MIN_MS-1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MAX_MS,&option)==EINVAL&&
			endpoint->rto_max_ms==2000,
			"reject a TCP retransmission timeout ceiling below one second"
		);
		value=(int)TCP_RTO_MAX_DEFAULT_MS+1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MAX_MS,&option)==EINVAL&&
			endpoint->rto_max_ms==2000,
			"reject a TCP retransmission timeout ceiling above two minutes"
		);
		value=(int)TCP_RTO_MAX_DEFAULT_MS;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MAX_MS,&option)==0&&
			endpoint->rto_max_ms==TCP_RTO_MAX_DEFAULT_MS,
			"accept and restore the Linux TCP retransmission timeout ceiling"
		);
		check(
			endpoint->rto_min_ms==TCP_RTO_MIN_DEFAULT_MS,
			"initialize the Linux TCP retransmission timeout floor"
		);
		value=1500;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MIN_US,&option)==0&&
			endpoint->rto_min_ms==TCP_TIMEOUT_MIN_MS,
			"round and set the TCP retransmission timeout floor"
		);
		spinlock_lock(&endpoint->lock);
		backed_off=tcp_rto_backoff_locked(endpoint,0);
		spinlock_unlock(&endpoint->lock);
		check(backed_off==TCP_TIMEOUT_MIN_MS,"enforce the TCP retransmission timeout floor");
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_RTO_MIN_US,&option,&option_length
			)==0&&value==2000&&option_length==sizeof(value),
			"read the rounded TCP retransmission timeout floor"
		);
		value=1000;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MIN_US,&option)==EINVAL&&
			endpoint->rto_min_ms==TCP_TIMEOUT_MIN_MS,
			"reject a TCP retransmission timeout floor below two timer ticks"
		);
		value=200001;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MIN_US,&option)==EINVAL&&
			endpoint->rto_min_ms==TCP_TIMEOUT_MIN_MS,
			"reject a TCP retransmission timeout floor above 200 milliseconds"
		);
		value=TCP_RTO_MIN_DEFAULT_MS*1000U;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_RTO_MIN_US,&option)==0&&
			endpoint->rto_min_ms==TCP_RTO_MIN_DEFAULT_MS,
			"accept and restore the Linux TCP retransmission timeout floor"
		);
		spinlock_lock(&endpoint->lock);
		check(
			endpoint->rto_ms==TCP_INITIAL_RTO_MS,
			"initialize the RFC 6298 TCP retransmission timeout"
		);
		tcp_rtt_sample_locked(endpoint,100000);
		check(
			endpoint->srtt_us==100000&&endpoint->rttvar_us==50000&&
			endpoint->min_rtt_us==100000&&endpoint->rto_ms==300,
			"initialize TCP RTT state from the first sample"
		);
		tcp_rtt_sample_locked(endpoint,120000);
		tcp_info_snapshot_locked(endpoint,&info);
		check(
			endpoint->srtt_us==102500&&endpoint->rttvar_us==42500&&
			endpoint->min_rtt_us==100000&&endpoint->rto_ms==273&&
			info.tcpi_rtt==102500&&info.tcpi_rttvar==42500&&
			info.tcpi_min_rtt==100000&&info.tcpi_rto==273000,
			"smooth and report TCP RTT and adaptive RTO state"
		);
		endpoint->srtt_us=0;
		endpoint->rttvar_us=0;
		endpoint->min_rtt_us=0;
		endpoint->rto_ms=TCP_INITIAL_RTO_MS;
		spinlock_unlock(&endpoint->lock);
		check(
			endpoint->delack_max_ms==TCP_DELACK_MAX_DEFAULT_MS,
			"initialize the Linux TCP delayed ACK ceiling"
		);
		value=1500;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DELACK_MAX_US,&option)==0&&
			endpoint->delack_max_ms==TCP_TIMEOUT_MIN_MS,
			"round and set the TCP delayed ACK ceiling"
		);
		spinlock_lock(&endpoint->lock);
		delayed_ack=tcp_delayed_ack_timeout_locked(endpoint);
		tcp_info_snapshot_locked(endpoint,&info);
		spinlock_unlock(&endpoint->lock);
		check(delayed_ack==TCP_TIMEOUT_MIN_MS,"enforce the TCP delayed ACK ceiling");
		check(info.tcpi_ato==2000,"report the effective delayed ACK timeout in TCP_INFO");
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_DELACK_MAX_US,&option,&option_length
			)==0&&value==2000&&option_length==sizeof(value),
			"read the rounded TCP delayed ACK ceiling"
		);
		value=1000;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DELACK_MAX_US,&option)==EINVAL&&
			endpoint->delack_max_ms==TCP_TIMEOUT_MIN_MS,
			"reject a TCP delayed ACK ceiling below two timer ticks"
		);
		value=200001;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DELACK_MAX_US,&option)==EINVAL&&
			endpoint->delack_max_ms==TCP_TIMEOUT_MIN_MS,
			"reject a TCP delayed ACK ceiling above 200 milliseconds"
		);
		value=TCP_DELACK_MAX_DEFAULT_MS*1000U;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DELACK_MAX_US,&option)==0&&
			endpoint->delack_max_ms==TCP_DELACK_MAX_DEFAULT_MS,
			"accept and restore the Linux TCP delayed ACK ceiling"
		);
		value=-1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_IS_MPTCP,&option,&option_length
			)==0&&value==0&&option_length==sizeof(value),
			"report a regular TCP socket as non-MPTCP"
		);
		value=0x12345678;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_CC_INFO,&option,&option_length
			)==0&&option_length==0&&value==0x12345678,
			"report no private congestion-control data for TCP Reno"
		);
		value=0x12345678;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_ULP,&option,&option_length
			)==0&&option_length==0&&value==0x12345678,
			"report no attached TCP upper-layer protocol"
		);
		option=(socket_buffer){
			.address=(uintn_t)ulp_name,
			.length=sizeof(ulp_name),
		};
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_ULP,&option)==ENOENT,
			"reject an unavailable TCP upper-layer protocol"
		);
		option.length=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_ULP,&option)==EINVAL,
			"reject an empty TCP upper-layer protocol option"
		);
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		value=-1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_TIMESTAMP,&option,&option_length
			)==0&&!(value&1)&&option_length==sizeof(value),
			"read the default millisecond TCP timestamp clock"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_TIMESTAMP,&option)==EPERM,
			"reject changing TCP timestamps without repair mode"
		);
		value=-1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN,&option,&option_length
			)==0&&value==0&&option_length==sizeof(value),
			"report server-side TCP Fast Open as disabled"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_FASTOPEN,&option)==0,
			"allow disabling server-side TCP Fast Open"
		);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_FASTOPEN,&option)==EOPNOTSUPP,
			"report unavailable server-side TCP Fast Open support"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_FASTOPEN,&option)==EINVAL,
			"reject a negative server-side TCP Fast Open queue"
		);
		endpoint->state=TCP_ESTABLISHED;
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_FASTOPEN,&option)==EINVAL,
			"reject changing server-side TCP Fast Open after connect"
		);
		endpoint->state=TCP_CLOSE;
		value=-1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_CONNECT,&option,&option_length
			)==0&&value==0&&option_length==sizeof(value),
			"report TCP Fast Open connect as disabled"
		);
		value=1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_CONNECT,&option
			)==EOPNOTSUPP,
			"report unavailable TCP Fast Open connect support"
		);
		value=-1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_CONNECT,&option
			)==EINVAL,
			"reject a negative TCP Fast Open connect setting"
		);
		value=2;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_CONNECT,&option
			)==EINVAL,
			"reject an oversized TCP Fast Open connect setting"
		);
		value=1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_NO_COOKIE,&option
			)==0&&endpoint->fastopen_no_cookie,
			"enable no-cookie TCP Fast Open policy"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_NO_COOKIE,&option,&option_length
			)==0&&value==1&&option_length==sizeof(value),
			"read the no-cookie TCP Fast Open policy"
		);
		endpoint->state=TCP_ESTABLISHED;
		value=0;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_NO_COOKIE,&option
			)==EINVAL&&endpoint->fastopen_no_cookie,
			"reject changing no-cookie TCP Fast Open policy after connect"
		);
		endpoint->state=TCP_CLOSE;
		value=-1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_NO_COOKIE,&option
			)==EINVAL&&endpoint->fastopen_no_cookie,
			"reject a negative no-cookie TCP Fast Open policy"
		);
		value=2;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_FASTOPEN_NO_COOKIE,&option
			)==EINVAL&&endpoint->fastopen_no_cookie,
			"reject an oversized no-cookie TCP Fast Open policy"
		);
		value=-1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_THIN_DUPACK,&option,&option_length
			)==0&&value==0&&option_length==sizeof(value),
			"report TCP thin-stream duplicate ACK compatibility as disabled"
		);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_THIN_DUPACK,&option)==0,
			"accept the legacy TCP thin-stream duplicate ACK option"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_THIN_DUPACK,&option)==EINVAL,
			"reject a negative TCP thin-stream duplicate ACK option"
		);
		value=2;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_THIN_DUPACK,&option)==EINVAL,
			"reject an oversized TCP thin-stream duplicate ACK option"
		);
		value=1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_THIN_LINEAR_TIMEOUTS,&option
			)==0&&endpoint->thin_lto,
			"enable linear TCP timeouts for thin streams"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_THIN_LINEAR_TIMEOUTS,&option,&option_length
			)==0&&value==1&&option_length==sizeof(value),
			"read the thin-stream linear timeout setting"
		);
		value=-1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_THIN_LINEAR_TIMEOUTS,&option
			)==EINVAL&&endpoint->thin_lto,
			"reject a negative thin-stream linear timeout setting"
		);
		value=2;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_THIN_LINEAR_TIMEOUTS,&option
			)==EINVAL&&endpoint->thin_lto,
			"reject an oversized thin-stream linear timeout setting"
		);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_INQ,&option)==0&&
			endpoint->recvmsg_inq,
			"enable TCP receive-queue ancillary reporting"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_INQ,&option,&option_length
			)==0&&value==1&&option_length==sizeof(value),
			"read the TCP receive-queue ancillary setting"
		);
		value=-1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_INQ,&option)==EINVAL&&
			endpoint->recvmsg_inq,
			"reject a negative TCP receive-queue ancillary setting"
		);
		value=2;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_INQ,&option)==EINVAL&&
			endpoint->recvmsg_inq,
			"reject an oversized TCP receive-queue ancillary setting"
		);
		endpoint->state=TCP_ESTABLISHED;
		endpoint->receive_bytes=9;
		check(
			tcp_recvmsg(&owner,&receive_message,&received)==0&&received==0&&
			receive_message.control_length==CMSG_SPACE(sizeof(inq)),
			"emit TCP receive-queue ancillary data on a zero-length read"
		);
		memcpy(&control_header,control,sizeof(control_header));
		memcpy(&inq,control+CMSG_ALIGN(sizeof(control_header)),sizeof(inq));
		check(
			control_header.cmsg_len==CMSG_LEN(sizeof(inq))&&
			control_header.cmsg_level==SOL_TCP&&
			control_header.cmsg_type==TCP_CM_INQ&&inq==9,
			"report the queued TCP byte count through TCP_CM_INQ"
		);
		memzero(control,sizeof(control));
		receive_message.control_length=0;
		endpoint->receive_bytes=0;
		endpoint->peer_fin=true;
		check(
			tcp_recvmsg(&owner,&receive_message,&received)==0&&
			receive_message.control_length==CMSG_SPACE(sizeof(inq)),
			"emit TCP receive-queue ancillary data after FIN"
		);
		memcpy(&inq,control+CMSG_ALIGN(sizeof(control_header)),sizeof(inq));
		check(inq==1,"report the Linux TCP_INQ FIN sentinel");
		endpoint->peer_fin=false;
		endpoint->state=TCP_CLOSE;
		value=-1;
		check(
			tcp_setsockopt(
				&owner,SOL_TCP,TCP_USER_TIMEOUT,&option
			)==EINVAL&&endpoint->user_timeout_ms==2500,
			"reject a negative TCP user timeout"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_SYNCNT,&option)==EINVAL&&
			endpoint->syn_retries==3,
			"reject a zero TCP SYN retry limit"
		);
		value=17;
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_LINGER2,&option)==0&&
			endpoint->linger2==17,
			"set the orphaned FIN-WAIT-2 lifetime"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_LINGER2,&option,&option_length
			)==0&&value==17&&option_length==sizeof(value),
			"read the orphaned FIN-WAIT-2 lifetime"
		);
		value=INT_MAX;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_LINGER2,&option)==0&&
			endpoint->linger2==TCP_FIN_WAIT2_MAX_SECONDS,
			"clamp the orphaned FIN-WAIT-2 lifetime to Linux's maximum"
		);
		value=INT_MIN;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_LINGER2,&option)==0&&endpoint->linger2==-1,
			"normalize a negative orphaned FIN-WAIT-2 lifetime"
		);
		spinlock_lock(&endpoint->lock);
		immediate=tcp_fin_wait2_timeout_ms_locked(endpoint)==0;
		endpoint->state=TCP_FIN_WAIT2;
		endpoint->released=true;
		reset_required=tcp_fin_wait2_reset_locked(endpoint);
		endpoint->state=TCP_CLOSE;
		endpoint->released=false;
		spinlock_unlock(&endpoint->lock);
		check(
			immediate&&reset_required,
			"reset a negative-linger orphaned FIN-WAIT-2 endpoint"
		);
		spinlock_lock(&endpoint->lock);
		endpoint->rto_ms=10000;
		spinlock_unlock(&endpoint->lock);
		value=1;
		linger_set=tcp_setsockopt(&owner,SOL_TCP,TCP_LINGER2,&option)==0;
		spinlock_lock(&endpoint->lock);
		lifetime_valid=tcp_fin_wait2_timeout_ms_locked(endpoint)==35000;
		endpoint->rto_ms=TCP_INITIAL_RTO_MS;
		spinlock_unlock(&endpoint->lock);
		check(
			linger_set&&lifetime_valid,
			"bound orphaned FIN-WAIT-2 lifetime by retransmission time"
		);
		value=17;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_LINGER2,&option)==0&&
			endpoint->linger2==17,
			"restore the orphaned FIN-WAIT-2 lifetime"
		);
		value=10;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DEFER_ACCEPT,&option)==0&&
			endpoint->defer_accept_retries==tcp_defer_accept_retries(10),
			"set the deferred TCP accept timeout"
		);
		value=0;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_DEFER_ACCEPT,&option,&option_length
			)==0&&value==tcp_defer_accept_seconds(endpoint->defer_accept_retries)&&
			option_length==sizeof(value),
			"read the deferred TCP accept timeout"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_DEFER_ACCEPT,&option)==0&&
			endpoint->defer_accept_retries==0,
			"disable deferred TCP accept"
		);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_CORK,&option)==0&&endpoint->cork,
			"enable TCP corking"
		);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_NODELAY,&option)==0&&
			endpoint->nodelay&&endpoint->cork,
			"enable TCP_NODELAY without clearing TCP_CORK"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_NODELAY,&option)==0&&
			!endpoint->nodelay&&endpoint->cork,
			"clear TCP_NODELAY without clearing TCP_CORK"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_CORK,&option)==0&&!endpoint->cork,
			"flush and disable TCP corking"
		);
		value=1;
		option_length=sizeof(value);
		check(
			tcp_getsockopt(
				&owner,SOL_TCP,TCP_CORK,&option,&option_length
			)==0&&!value&&option_length==sizeof(value),
			"read back the cleared TCP cork state"
		);
		value=0;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_QUICKACK,&option)==0&&
			!endpoint->quickack,
			"disable TCP quick acknowledgements"
		);
		spinlock_lock(&endpoint->lock);
		endpoint->state=TCP_ESTABLISHED;
		endpoint->flow=flow;
		endpoint->snd_nxt=sequence;
		endpoint->rcv_nxt=acknowledgement;
		endpoint->ack_pending=true;
		endpoint->ack_deadline=123;
		spinlock_unlock(&endpoint->lock);
		value=1;
		check(
			tcp_setsockopt(&owner,SOL_TCP,TCP_QUICKACK,&option)==0&&
			endpoint->quickack==TCP_QUICKACK_INITIAL&&
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"reenable TCP quick acknowledgements and flush a delayed ACK"
		);
		spinlock_lock(&endpoint->lock);
		check(
			tcp_ack_schedule_locked(endpoint,TH_ACK,true,false,false)&&
			endpoint->quickack==TCP_QUICKACK_INITIAL-1U&&
			!endpoint->ack_pending,
			"consume one TCP quick-ack budget for new data"
		);
		check(
			tcp_ack_schedule_locked(endpoint,TH_ACK,true,false,false)&&
			!endpoint->quickack&&!endpoint->ack_pending,
			"leave TCP quick-ack mode after its bounded budget"
		);
		check(
			!tcp_ack_schedule_locked(endpoint,TH_ACK,true,false,false)&&
			endpoint->ack_pending&&endpoint->ack_deadline,
			"delay the next ordinary TCP data acknowledgement"
		);
		check(
			tcp_timer_deadline_locked(endpoint,0)==endpoint->ack_deadline,
			"select the pending TCP delayed-ack deadline"
		);
		check(
			tcp_timer_wait_delay_ms(100,140,0)==40&&
			tcp_timer_wait_delay_ms(100,1000,0)==900&&
			tcp_timer_wait_delay_ms(100,UINT64_MAX,0)==0&&
			tcp_timer_wait_delay_ms(100,140,1)==1&&
			tcp_timer_wait_delay_ms(140,100,0)==1,
			"sleep to the nearest TCP deadline, or until one is armed"
		);
		check(
			tcp_resource_probe_deadline(100)==100U+TCP_RESOURCE_PROBE_MS&&
			tcp_resource_probe_deadline(UINT64_MAX-100U)==UINT64_MAX,
			"delay TCP retransmits after local resource pressure"
		);
		check(
			tcp_ack_schedule_locked(endpoint,TH_ACK,true,false,false)&&
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"acknowledge every second ordinary TCP data segment"
		);
		check(
			!tcp_ack_schedule_locked(
				endpoint,TH_ACK|TH_PUSH,true,false,false
			)&&endpoint->ack_pending&&endpoint->ack_deadline,
			"delay the acknowledgement for in-order TCP PSH data"
		);
		check(
			tcp_ack_schedule_locked(endpoint,TH_ACK,true,false,false)&&
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"acknowledge the segment following in-order TCP PSH data"
		);
		endpoint->state=TCP_CLOSE;
		endpoint->rcv_nxt=acknowledgement;
		endpoint->ack_pending=true;
		endpoint->ack_deadline=123;
		spinlock_unlock(&endpoint->lock);
		tcp_ack_sent(endpoint,acknowledgement-1U,0);
		spinlock_lock(&endpoint->lock);
		check(
			endpoint->ack_pending&&endpoint->ack_deadline==123,
			"retain a delayed TCP acknowledgement after a stale ACK output"
		);
		spinlock_unlock(&endpoint->lock);
		tcp_ack_sent(endpoint,acknowledgement,0);
		spinlock_lock(&endpoint->lock);
		check(
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"cancel a delayed TCP acknowledgement after current ACK output"
		);
		spinlock_unlock(&endpoint->lock);
		spinlock_lock(&endpoint->lock);
		endpoint->state=TCP_ESTABLISHED;
		endpoint->rcv_nxt=acknowledgement;
		spinlock_unlock(&endpoint->lock);
		tcp_ack_output_failed(endpoint,acknowledgement,ENOMEM);
		spinlock_lock(&endpoint->lock);
		check(
			endpoint->ack_pending&&endpoint->ack_deadline,
			"retry a current TCP acknowledgement after transient output failure"
		);
		endpoint->ack_deadline=1;
		spinlock_unlock(&endpoint->lock);
		tcp_ack_output_failed(endpoint,acknowledgement,EAGAIN);
		spinlock_lock(&endpoint->lock);
		check(
			endpoint->ack_pending&&endpoint->ack_deadline==1,
			"preserve an earlier TCP acknowledgement retry deadline"
		);
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
		endpoint->rcv_nxt=acknowledgement+1U;
		spinlock_unlock(&endpoint->lock);
		tcp_ack_output_failed(endpoint,acknowledgement,ENOBUFS);
		spinlock_lock(&endpoint->lock);
		check(
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"ignore a stale TCP acknowledgement output failure"
		);
		endpoint->rcv_nxt=acknowledgement;
		spinlock_unlock(&endpoint->lock);
		tcp_ack_output_failed(endpoint,acknowledgement,ENETUNREACH);
		spinlock_lock(&endpoint->lock);
		check(
			!endpoint->ack_pending&&!endpoint->ack_deadline,
			"do not retry a deterministic TCP acknowledgement output failure"
		);
		endpoint->state=TCP_CLOSE;
		spinlock_unlock(&endpoint->lock);
	}
	scaled_syn=tcp_segment_new_scaled(
		&flow,syn_sequence,0,TH_SYN,65535,1460,5,NULL,0
	);
	check(scaled_syn!=NULL,"allocate a scaled TCP SYN segment");
	if(scaled_syn){
		const struct tcphdr*header=(const struct tcphdr*)scaled_syn->packet;
		const uint8_t*options=scaled_syn->packet+sizeof(*header);
		check(
			header->doff*4U==32U&&options[0]==TCPOPT_MAXSEG&&
			options[1]==TCPOLEN_MAXSEG&&
			options[4]==TCPOPT_SACK_PERMITTED&&
			options[5]==TCPOLEN_SACK_PERMITTED&&
			options[6]==TCPOPT_NOP&&options[7]==TCPOPT_NOP&&
			options[8]==TCPOPT_NOP&&options[9]==TCPOPT_WINDOW&&
			options[10]==TCPOLEN_WINDOW&&options[11]==5&&
			tcp_parse_mss(options,12,0)==1460&&
			tcp_parse_window_scale(options,12)==5&&
			tcp_parse_sack_permitted(options,12),
			"encode and parse TCP MSS, SACK, and Window Scale options"
		);
		check(
			tcp_parse_sack_permitted(
				sack_permitted,sizeof(sack_permitted)
			),
			"parse a standalone TCP SACK-permitted option"
		);
		check(
			tcp_parse_window_scale(excessive_scale,sizeof(excessive_scale))==
				TCP_MAX_WINSHIFT,
			"clamp an excessive TCP Window Scale option"
		);
		spinlock_lock(&endpoint->lock);
		endpoint->receive_limit=8U*1024U*1024U;
		endpoint->window_clamp=0;
		endpoint->rcv_wscale=tcp_receive_scale_locked(endpoint);
		endpoint->window_scale_enabled=true;
		endpoint->snd_wscale=3;
		endpoint->sack_enabled=true;
		tcp_info_snapshot_locked(endpoint,&info);
		check(
			endpoint->rcv_wscale==8&&
			tcp_peer_window_locked(endpoint,8192)==65536U&&
			tcp_syn_receive_window_locked(endpoint)==TCP_MAXWIN&&
			tcp_receive_window_bytes_locked(endpoint)>
				tcp_receive_window_locked(endpoint)&&
			(info.tcpi_options&(TCPI_OPT_WSCALE|TCPI_OPT_SACK))==
				(TCPI_OPT_WSCALE|TCPI_OPT_SACK)&&
			info.tcpi_snd_wscale==3&&info.tcpi_rcv_wscale==8,
			"select, apply, and report TCP window scaling"
		);
		endpoint->window_clamp=TCP_MAXWIN;
		check(
			tcp_receive_scale_locked(endpoint)==0,
			"honor the receive-window clamp when selecting a scale"
		);
		endpoint->window_clamp=0;
		endpoint->receive_limit=sizeof(tcp_rx_chunk)+7U;
		endpoint->receive_bytes=0;
		endpoint->receive_charge=0;
		endpoint->rcv_wscale=3;
		check(
			tcp_receive_window_bytes_locked(endpoint)==7&&
			tcp_receive_window_locked(endpoint)==0,
			"avoid over-advertising a sub-scale receive window"
		);
		endpoint->receive_limit=TCP_RECEIVE_BUFFER;
		endpoint->rcv_wscale=tcp_receive_scale_locked(endpoint);
		spinlock_unlock(&endpoint->lock);
		tcp_tx_put(scaled_syn);
		scaled_syn=NULL;
		spinlock_lock(&endpoint->lock);
		endpoint->window_scale_enabled=false;
		endpoint->snd_wscale=0;
		endpoint->sack_enabled=false;
		spinlock_unlock(&endpoint->lock);
	}
	{
		tcp_sack_block blocks[2]={
			{.left=UINT32_C(0x10203040),.right=UINT32_C(0x10203140)},
			{.left=UINT32_C(0x50607080),.right=UINT32_C(0x50607280)},
		};
		sack_segment=tcp_segment_new_sack(
			&flow,sequence,acknowledgement,TH_ACK,4096,
			blocks,ARRAY_SIZE(blocks)
		);
		check(sack_segment!=NULL,"build a TCP selective acknowledgement");
		if(sack_segment){
			const struct tcphdr*header=(const struct tcphdr*)sack_segment->packet;
			const uint8_t*options=sack_segment->packet+sizeof(*header);
			tcp_sack_block parsed[TCP_SACK_BLOCK_MAX];
			uint32_t left[2],right[2];
			uint16_t checksum=UINT16_MAX;
			size_t parsed_count=tcp_parse_sack_blocks(
				options,(size_t)header->doff*4U-sizeof(*header),
				parsed,ARRAY_SIZE(parsed)
			);
			for(size_t i=0;i<ARRAY_SIZE(blocks);i++){
				memcpy(&left[i],options+4U+i*TCP_SACK_BLOCK_LENGTH,sizeof(left[i]));
				memcpy(&right[i],options+8U+i*TCP_SACK_BLOCK_LENGTH,sizeof(right[i]));
			}
			check(
				header->doff*4U==40U&&options[0]==TCPOPT_NOP&&
				options[1]==TCPOPT_NOP&&options[2]==TCPOPT_SACK&&
				options[3]==TCP_SACK_OPTION_BASE+2U*TCP_SACK_BLOCK_LENGTH&&
				ntohl(left[0])==blocks[0].left&&ntohl(right[0])==blocks[0].right&&
				ntohl(left[1])==blocks[1].left&&ntohl(right[1])==blocks[1].right&&
				parsed_count==ARRAY_SIZE(blocks)&&
				parsed[0].left==blocks[0].left&&parsed[0].right==blocks[0].right&&
				parsed[1].left==blocks[1].left&&parsed[1].right==blocks[1].right&&
				inet_flow_checksum(
					&flow,IPPROTO_TCP,sack_segment->packet,
					sack_segment->length,&checksum
				)==0&&checksum==0,
				"encode bounded TCP SACK blocks in network byte order"
			);
			tcp_tx_put(sack_segment);
			sack_segment=NULL;
		}
	}
	scoreboard=tcp_endpoint_new(NULL,AF_INET);
	check(scoreboard!=NULL,"allocate a TCP SACK sender scoreboard endpoint");
	if(scoreboard){
		tcp_tx_segment*first=tcp_segment_new(
			&flow,1000,acknowledgement,TH_ACK,4096,0,payload,8
		);
		tcp_tx_segment*second=tcp_segment_new(
			&flow,1008,acknowledgement,TH_ACK|TH_FIN,4096,0,payload+8,8
		);
		tcp_sack_block duplicate={.left=1000,.right=1008};
		tcp_sack_block old_duplicate={.left=992,.right=1000};
		tcp_sack_block out_of_order_duplicate[2]={
			{.left=1009,.right=1011},
			{.left=1008,.right=1016},
		};
		tcp_sack_block partial={.left=1010,.right=1016};
		tcp_sack_block complete={.left=1008,.right=1016};
		uint32_t highest=UINT32_MAX;
		check(first&&second,"allocate TCP segments for SACK sender accounting");
		if(first&&second){
			spinlock_lock(&scoreboard->lock);
			scoreboard->state=TCP_ESTABLISHED;
			scoreboard->sack_enabled=true;
			scoreboard->snd_una=1000;
			tcp_tx_queue_locked(scoreboard,first);
			tcp_tx_queue_locked(scoreboard,second);
			first->output_begun=second->output_begun=true;
			check(
				!tcp_highest_sacked_locked(scoreboard,&highest)&&
				highest==UINT32_MAX,
				"bypass TCP scoreboard scans without cached SACKed payload"
			);
			check(
				tcp_sack_update_locked(scoreboard,1000,&duplicate,1)==0&&
				!first->sacked&&!second->sacked,
				"ignore a duplicate SACK block at the cumulative acknowledgement"
			);
			check(
				tcp_sack_update_locked(scoreboard,1000,&old_duplicate,1)==0&&
				scoreboard->dsack_dups==1,
				"recognize a duplicate SACK block below the cumulative acknowledgement"
			);
			check(
				tcp_sack_update_locked(scoreboard,1000,&partial,1)==0&&
				!first->sacked&&!second->sacked,
				"ignore a SACK block that only partially covers a queued segment"
			);
			check(
				tcp_sack_update_locked(scoreboard,1000,&complete,1)==1&&
				!first->sacked&&second->sacked&&scoreboard->sacked_bytes==8&&
				tcp_highest_sacked_locked(scoreboard,&highest)&&highest==1016,
				"mark only the fully selectively acknowledged TCP segment"
			);
			check(
				tcp_sack_update_locked(
					scoreboard,1000,out_of_order_duplicate,
					ARRAY_SIZE(out_of_order_duplicate)
				)==0&&scoreboard->dsack_dups==2,
				"recognize a DSACK contained in a following out-of-order block"
			);
			tcp_info_snapshot_locked(scoreboard,&info);
			check(
				info.tcpi_ca_state==TCP_CA_Disorder&&
				/*
				 * tcpi_unacked counts segments already handed to the
				 * device. This scoreboard is driven straight through the
				 * queue and retire helpers without ever transmitting, and
				 * the notsent_bytes expectations below depend on that, so
				 * the in-flight count is zero here by construction.
				 */
				info.tcpi_unacked==0&&info.tcpi_sacked==1&&
				info.tcpi_delivered==1&&info.tcpi_dsack_dups==2,
				"report the TCP sender SACK scoreboard through TCP_INFO"
			);
			scoreboard->snd_wnd=33;
			scoreboard->congestion_window=13;
			check(
				tcp_inflight_locked(scoreboard)==9&&
				tcp_send_available_locked(scoreboard)==4&&
				tcp_first_unsacked_locked(scoreboard)==first,
				"exclude SACKed payload from TCP congestion flight accounting"
			);
			first->sacked=true;
			scoreboard->sacked_bytes+=first->payload_length;
			check(
				tcp_first_unsacked_locked(scoreboard)==second,
				"retain an unsatisfied TCP FIN when its payload was SACKed"
			);
			tcp_congestion_timeout_locked(scoreboard);
			check(
				!first->sacked&&!second->sacked&&
				!scoreboard->sacked_bytes&&tcp_inflight_locked(scoreboard)==17,
				"clear the TCP SACK scoreboard after a retransmission timeout"
			);
			check(
				tcp_sack_update_locked(scoreboard,1000,&complete,1)==1&&
				scoreboard->sacked_bytes==8,
				"restore cached TCP SACK payload accounting after a timeout"
			);
			tcp_tx_retire_locked(scoreboard,1012,&retired);
			check(
				scoreboard->sacked_bytes==4&&scoreboard->notsent_bytes==4&&
				tcp_inflight_locked(scoreboard)==1,
				"shrink cached TCP SACK payload after a partial cumulative ACK"
			);
			spinlock_unlock(&scoreboard->lock);
		}
		if(first)tcp_tx_put(first);
		if(second)tcp_tx_put(second);
	}
	reordering=tcp_endpoint_new(NULL,AF_INET);
	check(reordering!=NULL,"allocate a TCP sender reordering endpoint");
	if(reordering){
		tcp_tx_segment*segments[6]={0};
		tcp_tx_segment*adaptive=NULL;
		tcp_sack_block highest={.left=2040,.right=2048};
		tcp_sack_block lower={.left=2016,.right=2024};
		tcp_sack_block saturating={.left=2024,.right=2032};
		bool ready=true;
		for(size_t i=0;i<ARRAY_SIZE(segments);i++){
			segments[i]=tcp_segment_new(
				&flow,2000U+(uint32_t)i*8U,acknowledgement,
				TH_ACK,4096,0,payload+i*8U,8
			);
			if(!segments[i])ready=false;
		}
		check(ready,"allocate TCP sender reordering segments");
		if(ready){
			spinlock_lock(&reordering->lock);
			reordering->state=TCP_ESTABLISHED;
			reordering->sack_enabled=true;
			reordering->snd_una=2000;
			reordering->local_mss=8;
			reordering->peer_mss=8;
			for(size_t i=0;i<ARRAY_SIZE(segments);i++){
				tcp_tx_queue_locked(reordering,segments[i]);
				segments[i]->output_begun=true;
			}
			check(
				tcp_sack_update_locked(reordering,2000,&highest,1)==1&&
				reordering->reordering_events==0,
				"do not infer sender reordering from an initial high SACK"
			);
			segments[0]->retransmitted=true;
			tcp_tx_retire_locked(reordering,2008,&retired);
			check(
				reordering->reordering_events==0,
				"exclude retransmitted holes from sender reordering evidence"
			);
			check(
				tcp_sack_update_locked(reordering,2008,&lower,1)==1&&
				reordering->reordering_events==1&&reordering->reordering==4,
				"record sender reordering when SACK fills an original hole"
			);
			tcp_tx_retire_locked(reordering,2016,&retired);
			check(
				reordering->reordering_events==2&&reordering->reordering==5,
				"record sender reordering when a cumulative ACK fills an original hole"
			);
			reordering->reordering_events=UINT32_MAX;
			check(
				tcp_sack_update_locked(reordering,2016,&saturating,1)==1&&
				reordering->reordering_events==UINT32_MAX,
				"saturate the TCP sender reordering event counter"
			);
			tcp_info_snapshot_locked(reordering,&info);
			check(
				info.tcpi_reord_seen==UINT32_MAX&&info.tcpi_reordering==5,
				"report sender reordering events through TCP_INFO"
			);
			reordering->duplicate_acks=3;
			adaptive=tcp_duplicate_ack_update_locked(reordering);
			check(
				!adaptive&&reordering->duplicate_acks==4&&
				!reordering->fast_recovery,
				"defer fast retransmit below the learned reordering threshold"
			);
			if(adaptive){
				tcp_tx_put(adaptive);
				adaptive=NULL;
			}
			adaptive=tcp_duplicate_ack_update_locked(reordering);
			check(
				adaptive&&reordering->duplicate_acks==5&&
				reordering->fast_recovery,
				"enter fast recovery at the learned reordering threshold"
			);
			reordering->fast_recovery=false;
			tcp_congestion_timeout_locked(reordering);
			check(
				reordering->reordering==TCP_REORDERING_DEFAULT&&
				!segments[2]->sacked&&!segments[3]->sacked&&!segments[5]->sacked,
				"reduce an overestimated reordering threshold after timeout"
			);
			spinlock_unlock(&reordering->lock);
			if(adaptive)tcp_tx_put(adaptive);
		}
		for(size_t i=0;i<ARRAY_SIZE(segments);i++)
			if(segments[i])tcp_tx_put(segments[i]);
	}
	message_segment=tcp_segment_new_message(
		&flow,sequence,acknowledgement,TH_ACK,4096,0,
		&transmit_message,11,37
	);
	check(message_segment!=NULL,"build a TCP segment directly from an iovec message");
	if(message_segment){
		const struct tcphdr*header=(const struct tcphdr*)message_segment->packet;
		uint16_t checksum=UINT16_MAX;
		size_t header_length=(size_t)header->doff*4U;
		check(
			header_length==TCP_HEADER_MIN&&message_segment->payload_length==37&&
			!memcmp(message_segment->packet+header_length,payload+11,37)&&
			inet_flow_checksum(
				&flow,IPPROTO_TCP,message_segment->packet,
				message_segment->length,&checksum
			)==0&&checksum==0,
			"copy a cross-iovec payload once and finalize its TCP checksum"
		);
		tcp_tx_put(message_segment);
		message_segment=NULL;
	}
	{
		tcp_endpoint*coalesced=tcp_endpoint_new(NULL,AF_INET);
		tcp_tx_segment*tail=tcp_segment_new(
			&flow,syn_sequence,acknowledgement,TH_ACK,4096,0,payload,11
		);
		tcp_tx_segment*replacement=NULL;
		check(coalesced&&tail,"allocate a TCP cross-send coalescing queue");
		if(coalesced&&tail){
			bool replaced;
			spinlock_lock(&coalesced->lock);
			coalesced->snd_una=syn_sequence;
			coalesced->snd_nxt=syn_sequence;
			tcp_tx_queue_locked(coalesced,tail);
			tail->corked=true;
			spinlock_unlock(&coalesced->lock);
			replacement=tcp_segment_append_message(
				&flow,tail,acknowledgement,TH_ACK|TH_PUSH,4096,
				&transmit_message,11,37
			);
			check(replacement!=NULL,"extend an unsent TCP tail across send messages");
			if(replacement){
				const struct tcphdr*header=(const struct tcphdr*)replacement->packet;
				uint16_t checksum=UINT16_MAX;
				size_t header_length=(size_t)header->doff*4U;
				spinlock_lock(&coalesced->lock);
				replaced=tcp_tx_replace_tail_locked(
					coalesced,tail,replacement,37
				);
				check(
					replaced&&!tail->queued&&replacement->queued&&
					coalesced->retransmit.head==&replacement->node&&
					coalesced->retransmit.tail==&replacement->node&&
					coalesced->retransmit.count==1&&
					coalesced->snd_nxt==syn_sequence+48U&&
					coalesced->send_bytes==48&&coalesced->notsent_bytes==48&&
					!coalesced->bytes_sent_total&&!coalesced->segments_out&&
					!coalesced->data_segments_out,
					"replace an unsent TCP tail without duplicating queue accounting"
				);
				tcp_tx_mark_transmitted_locked(coalesced,replacement);
				check(
					coalesced->bytes_sent_total==48&&
					coalesced->segments_out==1&&coalesced->data_segments_out==1,
					"account a coalesced TCP tail only after first output"
				);
				spinlock_unlock(&coalesced->lock);
				check(
					header_length==TCP_HEADER_MIN&&header->psh&&
					ntohl(header->seq)==syn_sequence&&
					ntohl(header->ack_seq)==acknowledgement&&
					ntohs(header->window)==4096&&
					replacement->payload_length==48&&
					!memcmp(replacement->packet+header_length,payload,48)&&
					inet_flow_checksum(
						&flow,IPPROTO_TCP,replacement->packet,
						replacement->length,&checksum
					)==0&&checksum==0,
					"preserve TCP payload order, headers, and checksum while coalescing"
				);
			}
		}
		if(tail)tcp_tx_put(tail);
		if(replacement)tcp_tx_put(replacement);
		if(coalesced)tcp_endpoint_put(coalesced);
	}
	{
		tcp_endpoint*unsent=tcp_endpoint_new(NULL,AF_INET);
		tcp_tx_segment*segments[3]={0};
		bool ready=unsent!=NULL;
		for(size_t i=0;i<ARRAY_SIZE(segments);i++){
			segments[i]=tcp_segment_new(
				&flow,sequence+(uint32_t)i*4U,acknowledgement,
				TH_ACK,4096,0,payload+i*4U,4
			);
			if(!segments[i])ready=false;
		}
		check(ready,"allocate a TCP transmitted-prefix queue");
		if(ready){
			spinlock_lock(&unsent->lock);
			unsent->snd_una=sequence;
			unsent->snd_nxt=sequence;
			for(size_t i=0;i<ARRAY_SIZE(segments);i++)
				tcp_tx_queue_locked(unsent,segments[i]);
			check(
				tcp_first_unsent_locked(unsent)==segments[0],
				"select the head of an entirely unsent TCP suffix"
			);
			tcp_tx_mark_transmitted_locked(unsent,segments[0]);
			tcp_tx_mark_transmitted_locked(unsent,segments[1]);
			tcp_info_snapshot_locked(unsent,&info);
			check(
				tcp_first_unsent_locked(unsent)==segments[2]&&
				info.tcpi_unacked==2&&info.tcpi_notsent_bytes==4&&
				info.tcpi_segs_out==2&&info.tcpi_data_segs_out==2&&
				info.tcpi_bytes_sent==8,
				"exclude an unsent TCP suffix from packets in flight"
			);
			tcp_tx_mark_transmitted_locked(unsent,segments[2]);
			tcp_info_snapshot_locked(unsent,&info);
			check(
				!tcp_first_unsent_locked(unsent)&&
				info.tcpi_unacked==3&&!info.tcpi_notsent_bytes&&
				info.tcpi_segs_out==3&&info.tcpi_data_segs_out==3&&
				info.tcpi_bytes_sent==12,
				"report the complete transmitted TCP flight"
			);
			spinlock_unlock(&unsent->lock);
		}
		for(size_t i=0;i<ARRAY_SIZE(segments);i++)
			if(segments[i])tcp_tx_put(segments[i]);
		if(unsent)tcp_endpoint_put(unsent);
	}
	{
		tcp_endpoint*lowat;
		tcp_tx_segment*tail;
		socket lowat_owner={
			.domain=AF_INET,
			.type=SOCK_STREAM,
			.protocol=IPPROTO_TCP,
		};
		socket_iovec append_iov={
			.base=(uintn_t)(payload+11),
			.length=5,
		};
		socket_message append_message={
			.iov=&append_iov,
			.iov_count=1,
			.length=append_iov.length,
			.flags=MSG_DONTWAIT|MSG_MORE,
		};
		socket_iovec blocked_iov={
			.base=(uintn_t)(payload+16),
			.length=1,
		};
		socket_message blocked_message={
			.iov=&blocked_iov,
			.iov_count=1,
			.length=blocked_iov.length,
			.flags=MSG_DONTWAIT|MSG_MORE,
		};
		int option_value=-1;
		socket_buffer lowat_option={
			.address=(uintn_t)&option_value,
			.length=sizeof(option_value),
		};
		socklen_t lowat_length=sizeof(option_value);
		size_t sent=SIZE_MAX;
		uint32_t poll_mask;
		bool combined=false,default_ready=false,direct_ready=false,strict_boundary=false;
		spinlock_init(&lowat_owner.lock);
		lowat=tcp_endpoint_new(&lowat_owner,AF_INET);
		tail=tcp_segment_new(
			&flow,syn_sequence,acknowledgement,TH_ACK,4096,0,payload,11
		);
		check(lowat&&tail,"allocate a TCP notsent-low-water endpoint");
		if(lowat&&tail){
			lowat_owner.private=lowat;
			check(
				tcp_getsockopt(
					&lowat_owner,SOL_TCP,TCP_NOTSENT_LOWAT,
					&lowat_option,&lowat_length
				)==0&&option_value==0&&lowat_length==sizeof(option_value),
				"report the raw default TCP notsent low-water value"
			);
			option_value=-1;
			check(
				tcp_setsockopt(
					&lowat_owner,SOL_TCP,TCP_NOTSENT_LOWAT,&lowat_option
				)==0&&lowat->notsent_lowat==UINT32_MAX,
				"preserve the TCP notsent low-water unsigned option bit pattern"
			);
			option_value=0;
			lowat_length=sizeof(option_value);
			check(
				tcp_getsockopt(
					&lowat_owner,SOL_TCP,TCP_NOTSENT_LOWAT,
					&lowat_option,&lowat_length
				)==0&&option_value==-1&&lowat_length==sizeof(option_value),
				"return the raw TCP notsent low-water option bit pattern"
			);
			option_value=0;
			check(
				tcp_setsockopt(
					&lowat_owner,SOL_TCP,TCP_NOTSENT_LOWAT,&lowat_option
				)==0&&!lowat->notsent_lowat,
				"restore the raw default TCP notsent low-water value"
			);
			spinlock_lock(&lowat->lock);
			lowat->state=TCP_ESTABLISHED;
			lowat->flow=flow;
			lowat->snd_una=syn_sequence;
			lowat->snd_nxt=syn_sequence;
			lowat->local_mss=32;
			lowat->peer_mss=32;
			tcp_tx_queue_locked(lowat,tail);
			tail->corked=true;
			default_ready=lowat->notsent_bytes==11&&
				tcp_notsent_lowat_ready_locked(lowat);
			lowat->notsent_lowat=11;
			spinlock_unlock(&lowat->lock);
			check(
				default_ready,
				"keep default TCP notsent low-water readiness with queued data"
			);
			check(
				tcp_sendmsg(&lowat_owner,&append_message,&sent)==0&&sent==5,
				"fill an appendable TCP tail at the notsent low-water limit"
			);
			spinlock_lock(&lowat->lock);
			if(lowat->retransmit.tail){
				container_val(current,lowat->retransmit.tail,tcp_tx_segment,node);
				combined=lowat->retransmit.count==1&&current->payload_length==16&&
					current->corked&&!current->transmitted&&
					lowat->notsent_bytes==16;
			}
			lowat->local_mss=16;
			lowat->peer_mss=16;
			lowat->notsent_lowat=16;
			strict_boundary=!tcp_notsent_lowat_ready_locked(lowat);
			spinlock_unlock(&lowat->lock);
			check(combined,"coalesce below-MSS TCP data without adding a queue node");
			poll_mask=tcp_poll(&lowat_owner,NULL);
			sent=SIZE_MAX;
			check(
				strict_boundary&&!(poll_mask&(POLLOUT|POLLWRNORM))&&
				tcp_sendmsg(&lowat_owner,&blocked_message,&sent)==EAGAIN&&
				sent==0,
				"block TCP writes at the exact notsent low-water boundary"
			);
			spinlock_lock(&lowat->lock);
			lowat->notsent_lowat=17;
			direct_ready=tcp_notsent_lowat_ready_locked(lowat);
			spinlock_unlock(&lowat->lock);
			check(
				direct_ready&&
				!(tcp_poll(&lowat_owner,NULL)&(POLLOUT|POLLWRNORM)),
				"retain TCP poll hysteresis below the direct-write low-water limit"
			);
			spinlock_lock(&lowat->lock);
			lowat->notsent_lowat=33;
			spinlock_unlock(&lowat->lock);
			check(
				tcp_poll(&lowat_owner,NULL)&(POLLOUT|POLLWRNORM),
				"restore TCP poll readiness below half the notsent low-water limit"
			);
		}
		if(tail)tcp_tx_put(tail);
		if(lowat)tcp_endpoint_put(lowat);
	}
	{
		tcp_endpoint*hints;
		socket hint_owner={
			.domain=AF_INET,
			.type=SOCK_STREAM,
			.protocol=IPPROTO_TCP,
		};
		socket_iovec hint_iov={
			.base=(uintn_t)payload,
			.length=3,
		};
		socket_message hint_message={
			.iov=&hint_iov,
			.iov_count=1,
			.length=hint_iov.length,
			.flags=MSG_DONTWAIT|MSG_MORE|MSG_EOR|MSG_CONFIRM|MSG_BATCH,
		};
		size_t sent=SIZE_MAX;
		bool queued=false;
		spinlock_init(&hint_owner.lock);
		hints=tcp_endpoint_new(&hint_owner,AF_INET);
		check(hints!=NULL,"allocate a TCP send-hint endpoint");
		if(hints){
			hint_owner.private=hints;
			spinlock_lock(&hints->lock);
			hints->state=TCP_ESTABLISHED;
			hints->flow=flow;
			hints->snd_una=syn_sequence;
			hints->snd_nxt=syn_sequence;
			spinlock_unlock(&hints->lock);
			check(
				tcp_sendmsg(&hint_owner,&hint_message,&sent)==0&&sent==3,
				"accept Linux TCP end-of-record, confirm, and batch send hints"
			);
			spinlock_lock(&hints->lock);
			if(hints->retransmit.tail){
				container_val(current,hints->retransmit.tail,tcp_tx_segment,node);
				queued=hints->retransmit.count==1&&current->payload_length==3&&
					current->corked&&!current->transmitted;
			}
			spinlock_unlock(&hints->lock);
			check(queued,"retain a hinted partial TCP message under MSG_MORE");
			hint_message.flags=MSG_DONTWAIT|MSG_ZEROCOPY;
			sent=SIZE_MAX;
			check(
				tcp_sendmsg(&hint_owner,&hint_message,&sent)==EOPNOTSUPP&&sent==0,
				"reject TCP zerocopy until its completion ABI is implemented"
			);
			tcp_endpoint_put(hints);
		}
	}
	urgent_segment=tcp_segment_new(
		&flow,sequence,acknowledgement,TH_ACK|TH_URG,4096,0,payload,5
	);
	check(urgent_segment!=NULL,"build a TCP urgent-data segment");
	if(urgent_segment){
		const struct tcphdr*header=(const struct tcphdr*)urgent_segment->packet;
		check(
			header->urg&&ntohs(header->urg_ptr)==5,
			"point a TCP urgent header at the final payload byte"
		);
		tcp_tx_put(urgent_segment);
		urgent_segment=NULL;
	}
	{
		static const uint8_t stream[]={0x61,0x62,0x63};
		tcp_endpoint*urgent=NULL;
		tcp_rx_chunk*chunk=NULL;
		socket urgent_owner={
			.domain=AF_INET,
			.type=SOCK_STREAM,
			.protocol=IPPROTO_TCP,
		};
		uint8_t normal_data[3]={0},oob_data=0;
		socket_iovec normal_iov={
			.base=(uintn_t)normal_data,
			.length=sizeof(normal_data),
		};
		socket_iovec oob_iov={
			.base=(uintn_t)&oob_data,
			.length=sizeof(oob_data),
		};
		socket_message normal_message={
			.iov=&normal_iov,
			.iov_count=1,
			.length=sizeof(normal_data),
		};
		socket_message oob_message={
			.iov=&oob_iov,
			.iov_count=1,
			.length=sizeof(oob_data),
			.flags=MSG_OOB|MSG_PEEK,
		};
		size_t received=0;
		int at_mark=0;
		intn_t ioctl_result=-1;
		uint32_t poll_mask;
		spinlock_init(&urgent_owner.lock);
		urgent=tcp_endpoint_new(&urgent_owner,AF_INET);
		check(urgent!=NULL,"allocate a TCP urgent-data endpoint");
		if(urgent){
			urgent_owner.private=urgent;
			chunk=network_selftest_tcp_chunk(stream,sizeof(stream));
			check(chunk!=NULL,"allocate a TCP urgent-data receive chunk");
			spinlock_lock(&urgent->lock);
			urgent->state=TCP_ESTABLISHED;
			urgent->closed=true;
			urgent->rcv_nxt=103;
			if(chunk){
				chunk->sequence=100;
				list_queue_push(&urgent->receive,&chunk->node);
				urgent->receive_bytes=sizeof(stream);
				urgent->receive_charge=chunk->charge;
				chunk=NULL;
			}
			tcp_urgent_update_locked(urgent,100,2,stream,sizeof(stream));
			check(
				urgent->urgent_sequence==101&&
				urgent->urgent_data==(TCP_URG_VALID|stream[1])&&
				!tcp_urgent_at_mark_locked(urgent),
				"capture a TCP urgent byte without moving the stream mark"
			);
			spinlock_unlock(&urgent->lock);
			check(
				tcp_recvmsg(&urgent_owner,&oob_message,&received)==0&&
				received==1&&oob_data==stream[1]&&
				has_bit(oob_message.result_flags,MSG_OOB),
				"peek the TCP urgent byte out of band"
			);
			received=0;
			check(
				tcp_recvmsg(&urgent_owner,&normal_message,&received)==0&&
				received==1&&normal_data[0]==stream[0],
				"stop ordinary TCP receive immediately before urgent data"
			);
			check(
				tcp_ioctl(
					&urgent_owner,SIOCATMARK,(uintn_t)&at_mark,NULL,
					&ioctl_result
				)==0&&at_mark==1&&ioctl_result==0,
				"report the Linux TCP urgent-data mark"
			);
			poll_mask=tcp_poll(&urgent_owner,NULL);
			check(has_bit(poll_mask,POLLPRI),"poll a valid TCP urgent byte as priority data");
			oob_message.flags=MSG_OOB;
			received=0;
			check(
				tcp_recvmsg(&urgent_owner,&oob_message,&received)==0&&
				received==1&&oob_data==stream[1],
				"consume the TCP urgent byte out of band"
			);
			check(
				!has_bit(tcp_poll(&urgent_owner,NULL),POLLPRI),
				"clear TCP priority readiness after consuming urgent data"
			);
			memzero(normal_data,sizeof(normal_data));
			normal_iov.length=sizeof(normal_data);
			normal_message.length=sizeof(normal_data);
			received=0;
			check(
				tcp_recvmsg(&urgent_owner,&normal_message,&received)==0&&
				received==1&&normal_data[0]==stream[2]&&
				!urgent->receive_bytes&&!urgent->urgent_data,
				"skip consumed out-of-band data in the ordinary TCP stream"
			);
			chunk=network_selftest_tcp_chunk(stream,sizeof(stream));
			check(chunk!=NULL,"allocate an inline TCP urgent-data chunk");
			spinlock_lock(&urgent_owner.lock);
			urgent_owner.oob_inline=true;
			spinlock_unlock(&urgent_owner.lock);
			spinlock_lock(&urgent->lock);
			urgent->rcv_nxt=203;
			if(chunk){
				chunk->sequence=200;
				list_queue_push(&urgent->receive,&chunk->node);
				urgent->receive_bytes=sizeof(stream);
				urgent->receive_charge=chunk->charge;
				chunk=NULL;
			}
			tcp_urgent_update_locked(urgent,200,2,stream,sizeof(stream));
			spinlock_unlock(&urgent->lock);
			oob_message.result_flags=0;
			received=0;
			check(
				tcp_recvmsg(&urgent_owner,&oob_message,&received)==EINVAL&&
				!received,
				"reject out-of-band receive when SO_OOBINLINE is enabled"
			);
			memzero(normal_data,sizeof(normal_data));
			received=0;
			check(
				tcp_recvmsg(&urgent_owner,&normal_message,&received)==0&&
				received==sizeof(stream)&&!memcmp(normal_data,stream,sizeof(stream))&&
				!urgent->receive_bytes&&!urgent->urgent_data,
				"deliver TCP urgent data inline with the ordinary stream"
			);
		}
		if(chunk)tcp_rx_free(chunk);
		if(urgent)tcp_endpoint_put(urgent);
	}
	reassembly=tcp_endpoint_new(NULL,AF_INET);
	check(reassembly!=NULL,"allocate a TCP out-of-order reassembly endpoint");
	if(reassembly){
		tcp_rx_chunk*chunks[4]={
			network_selftest_tcp_chunk(payload+10,10),
			network_selftest_tcp_chunk(payload+5,10),
			network_selftest_tcp_chunk(payload+15,10),
			network_selftest_tcp_chunk(payload+12,4),
		};
		uint8_t peeked[20]={0},drained[20]={0};
		socket_iovec peek_iov={
			.base=(uintn_t)peeked,
			.length=sizeof(peeked),
		};
		socket_iovec drain_iov={
			.base=(uintn_t)drained,
			.length=sizeof(drained),
		};
		socket_message peek_message={
			.iov=&peek_iov,
			.iov_count=1,
			.length=sizeof(peeked),
			.flags=MSG_PEEK,
		};
		socket_message drain_message={
			.iov=&drain_iov,
			.iov_count=1,
			.length=sizeof(drained),
		};
		uint8_t reassembled[20]={0};
		tcp_sack_block sack_blocks[TCP_SACK_BLOCK_MAX];
		tcp_sack_block duplicates[4]={0};
		size_t accepted[4]={0},copied=0,promoted=0,received=0;
		size_t initial_window,sack_count;
		uint32_t sack_generation=0,sack_acknowledgement;
		spinlock_lock(&reassembly->lock);
		reassembly->rcv_nxt=1000;
		reassembly->sack_enabled=true;
		initial_window=tcp_receive_window_bytes_locked(reassembly);
		for(size_t i=0;i<ARRAY_SIZE(chunks);i++)
			tcp_input_account_locked(reassembly,chunks[i]?chunks[i]->length:0);
		if(chunks[0])accepted[0]=tcp_rx_queue_out_of_order_locked(
			reassembly,chunks[0],1010,10,&duplicates[0]
		);
		check(
			chunks[0]&&accepted[0]==10,
			"queue a TCP segment beyond a receive gap"
		);
		if(accepted[0])chunks[0]=NULL;
		if(chunks[1])accepted[1]=tcp_rx_queue_out_of_order_locked(
			reassembly,chunks[1],1005,10,&duplicates[1]
		);
		check(
			chunks[1]&&accepted[1]==5&&
			duplicates[1].left==1010&&duplicates[1].right==1015,
			"trim a TCP segment that overlaps the next queued range"
		);
		if(accepted[1])chunks[1]=NULL;
		if(chunks[2])accepted[2]=tcp_rx_queue_out_of_order_locked(
			reassembly,chunks[2],1015,10,&duplicates[2]
		);
		check(
			chunks[2]&&accepted[2]==5&&
			duplicates[2].left==1015&&duplicates[2].right==1020,
			"trim a TCP segment that starts inside a queued range"
		);
		if(accepted[2])chunks[2]=NULL;
		if(chunks[3])accepted[3]=tcp_rx_queue_out_of_order_locked(
			reassembly,chunks[3],1012,4,&duplicates[3]
		);
		check(
			chunks[3]&&!accepted[3]&&
			duplicates[3].left==1012&&duplicates[3].right==1016,
			"discard a fully duplicated TCP out-of-order range"
		);
		check(
			reassembly->out_of_order_bytes==20&&
			reassembly->receive_bytes==0&&
			!reassembly->bytes_received_total&&
			reassembly->segments_in==4&&reassembly->data_segments_in==4&&
			tcp_receive_window_bytes_locked(reassembly)<initial_window,
			"separate incoming data packets from contiguous receive bytes"
		);
		tcp_dsack_record_locked(
			reassembly,duplicates[3].left,duplicates[3].right
		);
		sack_count=tcp_sack_blocks_locked(
			reassembly,sack_blocks,ARRAY_SIZE(sack_blocks),
			&sack_generation
		);
		check(
			sack_count==2&&
			sack_blocks[0].left==1012&&sack_blocks[0].right==1016&&
			sack_blocks[1].left==1005&&sack_blocks[1].right==1025&&
			sack_generation==reassembly->duplicate_sack_generation&&
			reassembly->duplicate_sack_valid,
			"retain a snapshotted DSACK until its ACK is sent"
		);
		sack_acknowledgement=reassembly->rcv_nxt;
		spinlock_unlock(&reassembly->lock);
		tcp_control_ack_sent(
			reassembly,sack_acknowledgement,sack_generation-1U
		);
		spinlock_lock(&reassembly->lock);
		check(
			reassembly->duplicate_sack_valid&&reassembly->segments_out==1,
			"preserve a DSACK after an older ACK completes"
		);
		spinlock_unlock(&reassembly->lock);
		tcp_control_ack_sent(
			reassembly,sack_acknowledgement,sack_generation
		);
		spinlock_lock(&reassembly->lock);
		check(
			!reassembly->duplicate_sack_valid&&reassembly->segments_out==2,
			"consume a DSACK after its matching ACK completes"
		);
		reassembly->rcv_nxt=1005;
		promoted=tcp_rx_promote_locked(reassembly);
		for(list*node=reassembly->receive.head;node;node=node->next){
			container_val(chunk,node,tcp_rx_chunk,node);
			size_t length=chunk->length-chunk->offset;
			memcpy(reassembled+copied,chunk->data+chunk->offset,length);
			copied+=length;
		}
		check(
			promoted==20&&reassembly->rcv_nxt==1025&&
			!reassembly->out_of_order.head&&
			reassembly->out_of_order_bytes==0&&
			reassembly->receive_bytes==20&&
			reassembly->bytes_received_total==20&&copied==20&&
			!memcmp(reassembled,payload+5,20),
			"account unique TCP bytes when promotion closes a receive gap"
		);
		tcp_info_snapshot_locked(reassembly,&info);
		check(
			reassembly->out_of_order_segments==4&&
			info.tcpi_rcv_ooopack==4&&info.tcpi_bytes_received==20&&
			info.tcpi_segs_in==4&&info.tcpi_data_segs_in==4,
			"report Linux TCP receive packet and unique-byte counters"
		);
		reassembly->state=TCP_ESTABLISHED;
		reassembly->closed=true;
		spinlock_unlock(&reassembly->lock);
		owner.private=reassembly;
		reassembly->owner=&owner;
		check(
			tcp_recvmsg(&owner,&peek_message,&received)==0&&
			received==sizeof(peeked)&&
			!memcmp(peeked,payload+5,sizeof(peeked))&&
			reassembly->receive_bytes==sizeof(peeked),
			"peek across every immediately queued TCP receive chunk"
		);
		received=0;
		check(
			tcp_recvmsg(&owner,&drain_message,&received)==0&&
			received==sizeof(drained)&&
			!memcmp(drained,payload+5,sizeof(drained))&&
			!reassembly->receive.head&&!reassembly->receive_bytes&&
			!reassembly->receive_charge,
			"drain every immediately queued TCP receive chunk in one call"
		);
		reassembly->owner=NULL;
		owner.private=endpoint;
		for(size_t i=0;i<ARRAY_SIZE(chunks);i++)if(chunks[i])tcp_rx_free(chunks[i]);
	}
	{
		tcp_endpoint*sack_order=tcp_endpoint_new(NULL,AF_INET);
		tcp_rx_chunk*older=network_selftest_tcp_chunk(payload,4);
		tcp_rx_chunk*newer=network_selftest_tcp_chunk(payload+8,4);
		tcp_rx_chunk*furthest=network_selftest_tcp_chunk(payload+12,4);
		tcp_rx_chunk*extension=network_selftest_tcp_chunk(payload+4,4);
		tcp_sack_block blocks[TCP_SACK_BLOCK_MAX]={0};
		tcp_sack_block duplicate={0};
		uint32_t generation=UINT32_MAX;
		size_t count=0;
		check(
			sack_order&&older&&newer&&furthest&&extension,
			"allocate TCP recent-SACK ordering state"
		);
		if(sack_order&&older&&newer&&furthest&&extension){
			spinlock_lock(&sack_order->lock);
			sack_order->rcv_nxt=1000;
			sack_order->sack_enabled=true;
			sack_order->receive_sack_generation=UINT32_MAX-1U;
			if(tcp_rx_queue_out_of_order_locked(
				sack_order,older,1010,4,&duplicate
			))older=NULL;
			if(tcp_rx_queue_out_of_order_locked(
				sack_order,newer,1030,4,&duplicate
			))newer=NULL;
			count=tcp_sack_blocks_locked(
				sack_order,blocks,ARRAY_SIZE(blocks),&generation
			);
			check(
				count==2&&!generation&&sack_order->receive_sack_generation==1&&
				blocks[0].left==1030&&blocks[0].right==1034&&
				blocks[1].left==1010&&blocks[1].right==1014,
				"emit the most recently received ordinary SACK block first"
			);
			if(tcp_rx_queue_out_of_order_locked(
				sack_order,furthest,1050,4,&duplicate
			))furthest=NULL;
			if(tcp_rx_queue_out_of_order_locked(
				sack_order,extension,1014,4,&duplicate
			))extension=NULL;
			count=tcp_sack_blocks_locked(
				sack_order,blocks,ARRAY_SIZE(blocks),&generation
			);
			check(
				count==3&&!generation&&
				blocks[0].left==1010&&blocks[0].right==1018&&
				blocks[1].left==1050&&blocks[1].right==1054&&
				blocks[2].left==1030&&blocks[2].right==1034,
				"prioritize the merged SACK block containing the newest range"
			);
			tcp_dsack_record_locked(sack_order,1002,1004);
			count=tcp_sack_blocks_locked(sack_order,blocks,2,&generation);
			check(
				count==2&&generation==sack_order->duplicate_sack_generation&&
				blocks[0].left==1002&&blocks[0].right==1004&&
				blocks[1].left==1010&&blocks[1].right==1018,
				"place DSACK before the most recent ordinary SACK at capacity"
			);
			sack_order->duplicate_sack_valid=false;
			sack_order->rcv_nxt=1010;
			check(
				tcp_rx_promote_locked(sack_order)==8,
				"promote the most recently reported ordinary SACK block"
			);
			count=tcp_sack_blocks_locked(
				sack_order,blocks,ARRAY_SIZE(blocks),&generation
			);
			check(
				count==2&&!generation&&
				blocks[0].left==1050&&blocks[0].right==1054&&
				blocks[1].left==1030&&blocks[1].right==1034,
				"retain prior SACK recency after cumulative promotion"
			);
			spinlock_unlock(&sack_order->lock);
		}
		if(older)tcp_rx_free(older);
		if(newer)tcp_rx_free(newer);
		if(furthest)tcp_rx_free(furthest);
		if(extension)tcp_rx_free(extension);
		if(sack_order)tcp_endpoint_put(sack_order);
	}
	segment=tcp_segment_new(
		&flow,sequence,0,TH_ACK|TH_FIN,4096,0,payload,sizeof(payload)
	);
	check(segment!=NULL,"allocate a TCP partial-ACK segment");
	if(!segment)goto done;
	spinlock_lock(&endpoint->lock);
	endpoint->flow=flow;
	endpoint->snd_una=sequence;
	endpoint->snd_nxt=sequence;
	endpoint->rcv_nxt=acknowledgement;
	endpoint->hop_limit=37;
	endpoint->dont_route=false;
	tcp_tx_queue_locked(endpoint,segment);
	endpoint->last_data_sent_ms=UINT64_MAX;
	endpoint->rto_recovery_active=false;
	endpoint->total_rto=0;
	segment->retries=0;
	segment->deadline=1;
	tcp_tx_initial_output_result_locked(endpoint,segment,ENOBUFS);
	check(
		!segment->transmitted&&segment->output_retry_pending&&
		endpoint->output_retry_count==1&&
		endpoint->notsent_bytes==sizeof(payload)&&
		segment->deadline>1&&endpoint->last_data_sent_ms==UINT64_MAX&&
		tcp_timer_deadline_locked(endpoint,0)==segment->deadline&&
		!endpoint->rto_recovery_active&&!endpoint->total_rto&&!segment->retries,
		"retry initial TCP output without entering retransmission recovery"
	);
	tcp_tx_initial_output_result_locked(endpoint,segment,0);
	check(
		segment->transmitted&&!segment->output_retry_pending&&
		!endpoint->output_retry_count&&!endpoint->notsent_bytes&&
		endpoint->last_data_sent_ms!=UINT64_MAX,
		"start the TCP retransmission timer only after initial output succeeds"
	);
	{
		tcp_endpoint*retry_endpoint=tcp_endpoint_new(NULL,AF_INET);
		tcp_tx_segment*retry_head=retry_endpoint?tcp_segment_new(
			&flow,100,0,TH_ACK,4096,0,payload,1
		):NULL;
		tcp_tx_segment*retry_tail=retry_endpoint?tcp_segment_new(
			&flow,101,0,TH_ACK,4096,0,payload+1,1
		):NULL;
		check(
			retry_endpoint&&retry_head&&retry_tail,
			"allocate a TCP initial-output retry queue"
		);
		if(retry_endpoint&&retry_head&&retry_tail){
			spinlock_lock(&retry_endpoint->lock);
			tcp_tx_queue_locked(retry_endpoint,retry_head);
			tcp_tx_mark_transmitted_locked(retry_endpoint,retry_head);
			retry_head->deadline=UINT64_MAX;
			tcp_tx_queue_locked(retry_endpoint,retry_tail);
			retry_tail->deadline=1;
			size_t available=tcp_send_available_locked(retry_endpoint);
			tcp_tx_initial_output_result_locked(
				retry_endpoint,retry_tail,ENOBUFS
			);
			check(
				tcp_timer_deadline_locked(retry_endpoint,0)==
					retry_tail->deadline&&
				retry_endpoint->output_retry_count==1&&
				retry_endpoint->notsent_bytes==1&&
				available&&!tcp_send_available_locked(retry_endpoint),
				"select an initial-output retry behind transmitted TCP data"
			);
			spinlock_unlock(&retry_endpoint->lock);
		}
		if(retry_head)tcp_tx_put(retry_head);
		if(retry_tail)tcp_tx_put(retry_tail);
		if(retry_endpoint)tcp_endpoint_put(retry_endpoint);
	}
	{
		bool nodelay=endpoint->nodelay;
		size_t mss=tcp_effective_mss_locked(endpoint);
		endpoint->nodelay=false;
		check(
			tcp_send_nagle_locked(endpoint,0,mss-1U,mss,false)&&
			!tcp_send_nagle_locked(endpoint,0,mss,mss,false),
			"hold a partial TCP segment behind transmitted data with Nagle"
		);
		endpoint->nodelay=true;
		check(
			!tcp_send_nagle_locked(endpoint,0,mss-1U,mss,false),
			"bypass Nagle when TCP_NODELAY is active"
		);
		endpoint->nodelay=nodelay;
		segment->nagle_pending=true;
		check(
			!tcp_nagle_flush_ready_locked(endpoint),
			"retain a Nagle tail behind transmitted data"
		);
		segment->transmitted=false;
		endpoint->notsent_bytes+=segment->payload_length;
		segment->corked=true;
		check(
			!tcp_nagle_flush_ready_locked(endpoint),
			"do not flush an explicit cork tail after an ACK"
		);
		segment->corked=false;
		check(
			tcp_nagle_flush_ready_locked(endpoint),
			"flush a Nagle tail after its transmitted prefix is acknowledged"
		);
		segment->transmitted=true;
		endpoint->notsent_bytes-=segment->payload_length;
		segment->nagle_pending=false;
	}
	tcp_rto_account_locked(endpoint,timer_read_milliseconds());
	check(
		segment->transmitted&&endpoint->last_data_sent_ms!=UINT64_MAX&&
		endpoint->chrono_type==TCP_CHRONO_BUSY&&
		endpoint->rto_recovery_active&&
		endpoint->rto_recovery_point==segment->end_sequence,
		"record TCP payload transmission and its RTO recovery boundary"
	);
	segment->transmit_started_ms=1000;
	endpoint->state=TCP_SYN_SENT;
	segment->retries=0;
	check(
		!tcp_retransmission_expired_locked(endpoint,segment,3500),
		"allow an initial TCP retransmission before user timeout"
	);
	segment->rto_retry_pending=true;
	check(
		tcp_retransmission_expired_locked(endpoint,segment,3500),
		"honor TCP user timeout after resource-blocked retransmission"
	);
	segment->rto_retry_pending=false;
	segment->retries=TCP_SYNCNT_MAX;
	check(
		!tcp_retransmission_expired_locked(endpoint,segment,3499)&&
		tcp_retransmission_expired_locked(endpoint,segment,3500),
		"apply TCP_USER_TIMEOUT at the exact retransmission boundary"
	);
	endpoint->user_timeout_ms=0;
	check(
		tcp_retransmission_expired_locked(endpoint,segment,1001),
		"restore the configured SYN retry limit when user timeout is disabled"
	);
	endpoint->user_timeout_ms=2500;
	endpoint->state=TCP_ESTABLISHED;
	segment->rto_ms=4000;
	segment->retries=1;
	endpoint->rto_backoff=0;
	check(
		tcp_retransmit_advance_rto_locked(endpoint,segment)==8000&&
		endpoint->rto_backoff==1,
		"retain exponential TCP backoff during initial slow start"
	);
	endpoint->slow_start_threshold=2U*tcp_effective_mss_locked(endpoint);
	segment->retries=TCP_THIN_LINEAR_RETRIES;
	check(
		tcp_retransmit_advance_rto_locked(endpoint,segment)==TCP_INITIAL_RTO_MS&&
		!endpoint->rto_backoff,
		"use the base retransmission timeout for a thin TCP stream"
	);
	segment->retries=TCP_THIN_LINEAR_RETRIES+1U;
	check(
		tcp_retransmit_advance_rto_locked(endpoint,segment)==8000&&
		endpoint->rto_backoff==1,
		"restore exponential TCP backoff after six thin-stream retries"
	);
	endpoint->keepalive=true;
	endpoint->keepalive_probes=1;
	endpoint->keepalive_last_activity_ms=5000;
	check(
		!tcp_keepalive_expired_locked(endpoint,7499)&&
		tcp_keepalive_expired_locked(endpoint,7500)&&
		tcp_keepalive_reset_locked(endpoint,7500),
		"apply TCP_USER_TIMEOUT after the first keepalive probe"
	);
	endpoint->state=TCP_FIN_WAIT2;
	endpoint->released=false;
	check(
		tcp_keepalive_state_locked(endpoint),
		"retain TCP keepalive for an application-owned FIN-WAIT-2 socket"
	);
	endpoint->released=true;
	check(
		!tcp_keepalive_state_locked(endpoint),
		"reserve released FIN-WAIT-2 sockets for linger expiry"
	);
	endpoint->released=false;
	endpoint->state=TCP_ESTABLISHED;
	endpoint->keepalive=true;
	endpoint->keepalive_interval=75;
	endpoint->keepalive_probes=2;
	endpoint->keepalive_deadline=6000;
	check(
		tcp_keepalive_probe_result_locked(
			endpoint,5000,6000,6500,ENOBUFS
		)&&endpoint->keepalive_probes==2&&
		endpoint->keepalive_deadline==6500+TCP_RESOURCE_PROBE_MS,
		"retry a locally blocked TCP keepalive probe without counting it"
	);
	check(
		!tcp_keepalive_probe_result_locked(
			endpoint,4999,endpoint->keepalive_deadline,7000,0
		)&&endpoint->keepalive_probes==2&&
		endpoint->keepalive_deadline==6500+TCP_RESOURCE_PROBE_MS,
		"discard a stale TCP keepalive probe result"
	);
	check(
		tcp_keepalive_probe_result_locked(
			endpoint,5000,endpoint->keepalive_deadline,7500,0
		)&&endpoint->keepalive_probes==3&&
		endpoint->keepalive_deadline==82500,
		"count a transmitted TCP keepalive probe"
	);
	endpoint->keepalive=false;
	endpoint->keepalive_deadline=0;
	endpoint->keepalive_probes=0;
	endpoint->rto_backoff=3;
	tcp_tx_retire_locked(endpoint,sequence+32U,&retired);
	check(
		endpoint->retransmit.head==&segment->node&&segment->queued&&
		segment->acknowledged_payload==32U&&endpoint->send_bytes==32U&&
		endpoint->bytes_acked_total==32U&&endpoint->snd_una==sequence+32U&&
		endpoint->rto_recovery_active&&!endpoint->rto_backoff,
		"account a partial cumulative TCP acknowledgement"
	);
	tcp_tx_retire_locked(endpoint,sequence+32U,&retired);
	check(
		segment->acknowledged_payload==32U&&endpoint->send_bytes==32U&&
		endpoint->bytes_acked_total==32U&&endpoint->snd_una==sequence+32U,
		"ignore a repeated cumulative TCP acknowledgement"
	);
	endpoint->bytes_retrans_total=0;
	endpoint->total_retransmits=0;
	tcp_retransmit_account_locked(endpoint,segment);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->bytes_retrans_total==32U&&
		info.tcpi_bytes_retrans==32U&&info.tcpi_total_retrans==1&&
		info.tcpi_bytes_sent==sizeof(payload)+32U&&
		info.tcpi_segs_out==2&&info.tcpi_data_segs_out==2&&
		!info.tcpi_retransmits&&info.tcpi_lost==1&&info.tcpi_retrans==1&&
		!info.tcpi_delivered,
		"distinguish current TCP retransmissions from timeout retry depth"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy!=NULL,
		"rebuild a partially acknowledged TCP segment"
	);
	if(copy){
		const struct tcphdr*header=(const struct tcphdr*)copy->packet;
		size_t header_length=(size_t)header->doff*4U;
		check(
			copy->sequence==sequence+32U&&copy->payload_length==32U&&
			has_bit(copy->flags,TH_FIN)&&
			ntohl(header->seq)==sequence+32U&&
			ntohl(header->ack_seq)==acknowledgement&&
			ntohs(header->window)==TCP_MAXWIN&&hop_limit==37&&
			!dont_route&&!memcmp(&snapshot_flow,&flow,sizeof(flow))&&
			header_length<=copy->length&&
			!memcmp(copy->packet+header_length,payload+32,32),
			"refresh TCP sequence, ACK, window, and unacknowledged payload"
		);
		tcp_tx_put(copy);
		copy=NULL;
	}
	spinlock_lock(&endpoint->lock);
	tcp_tx_retire_locked(
		endpoint,sequence+(uint32_t)sizeof(payload),&retired
	);
	tcp_info_snapshot_locked(endpoint,&info);
	check(
		endpoint->retransmit.head==&segment->node&&segment->queued&&
		endpoint->send_bytes==0&&segment->acknowledged_payload==sizeof(payload)&&
		endpoint->bytes_acked_total==sizeof(payload)&&
		info.tcpi_delivered==1,
		"retain FIN after all payload bytes are acknowledged"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy!=NULL&&
		/* This fixture starts just below the sequence wrap, so the sum has
		 * to stay 32-bit: widening it compares 0x1_0000_0020 against 0x20. */
		copy->sequence==sequence+(uint32_t)sizeof(payload)&&
		copy->payload_length==0&&copy->flags==(TH_ACK|TH_FIN),
		"rebuild FIN after all preceding payload is acknowledged"
	);
	if(copy){
		tcp_tx_put(copy);
		copy=NULL;
	}
	spinlock_lock(&endpoint->lock);
	tcp_tx_retire_locked(
		endpoint,sequence+(uint32_t)sizeof(payload)+1U,&retired
	);
	check(
		list_queue_empty(&endpoint->retransmit)&&!segment->queued&&
		endpoint->send_bytes==0&&
		endpoint->bytes_acked_total==sizeof(payload)&&
		!endpoint->rto_recovery_active&&
		endpoint->chrono_type==TCP_CHRONO_UNSPEC,
		"retire FIN without counting it as acknowledged payload"
	);
	spinlock_unlock(&endpoint->lock);
	check(
		tcp_retransmit_snapshot(
			endpoint,segment,&copy,&snapshot_flow,&hop_limit,&dont_route
		)==0&&copy==NULL,
		"skip a retransmission snapshot after ACK dequeue"
	);
	syn_segment=tcp_segment_new(
		&flow,syn_sequence,0,TH_SYN|TH_ACK,4096,1460,
		payload,16
	);
	check(syn_segment!=NULL,"allocate a TCP SYN payload segment");
	if(syn_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=syn_sequence;
		endpoint->snd_nxt=syn_sequence;
		tcp_tx_queue_locked(endpoint,syn_segment);
		tcp_tx_retire_locked(endpoint,syn_sequence+9U,&retired);
		check(
			syn_segment->acknowledged_payload==8U&&
			endpoint->send_bytes==8U&&
			endpoint->bytes_acked_total==sizeof(payload)+8U,
			"exclude SYN sequence space from payload ACK accounting"
		);
		spinlock_unlock(&endpoint->lock);
		check(
			tcp_retransmit_snapshot(
				endpoint,syn_segment,&copy,&snapshot_flow,
				&hop_limit,&dont_route
			)==0&&copy!=NULL&&copy->sequence==syn_sequence+9U&&
			copy->payload_length==8U&&!has_bit(copy->flags,TH_SYN),
			"trim acknowledged SYN payload from a retransmission"
		);
		if(copy){
			tcp_tx_put(copy);
			copy=NULL;
		}
		spinlock_lock(&endpoint->lock);
		tcp_tx_retire_locked(endpoint,syn_sequence+17U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&
			endpoint->send_bytes==0&&
			endpoint->bytes_acked_total==sizeof(payload)+16U,
			"retire the remaining SYN payload without double accounting"
		);
		spinlock_unlock(&endpoint->lock);
	}
	wrap_segment=tcp_segment_new(
		&flow,UINT32_MAX-4U,0,TH_ACK|TH_FIN,4096,0,payload,8
	);
	check(wrap_segment!=NULL,"allocate a wrapped TCP payload segment");
	if(wrap_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=UINT32_MAX-4U;
		endpoint->snd_nxt=UINT32_MAX-4U;
		tcp_tx_queue_locked(endpoint,wrap_segment);
		tcp_tx_retire_locked(endpoint,0U,&retired);
		check(
			wrap_segment->queued&&wrap_segment->acknowledged_payload==5U&&
			endpoint->send_bytes==3U&&endpoint->bytes_acked_total==sizeof(payload)+21U&&
			endpoint->snd_una==0U,
			"account a wrapped partial TCP acknowledgement"
		);
		spinlock_unlock(&endpoint->lock);
		check(
			tcp_retransmit_snapshot(
				endpoint,wrap_segment,&copy,&snapshot_flow,&hop_limit,&dont_route
			)==0&&copy!=NULL&&copy->sequence==0U&&copy->payload_length==3U&&
				has_bit(copy->flags,TH_FIN),
			"rebuild wrapped payload and FIN after a partial ACK"
		);
		if(copy){
			tcp_tx_put(copy);
			copy=NULL;
		}
		spinlock_lock(&endpoint->lock);
		tcp_tx_retire_locked(endpoint,4U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&endpoint->send_bytes==0&&
			endpoint->bytes_acked_total==sizeof(payload)+24U&&
			endpoint->snd_una==4U,
			"retire a wrapped payload and FIN exactly once"
		);
		spinlock_unlock(&endpoint->lock);
	}
	fin_segment=tcp_segment_new(
		&flow,UINT32_MAX,0,TH_ACK|TH_FIN,4096,0,NULL,0
	);
	check(fin_segment!=NULL,"allocate a wrapped FIN-only segment");
	if(fin_segment){
		spinlock_lock(&endpoint->lock);
		endpoint->snd_una=UINT32_MAX;
		endpoint->snd_nxt=UINT32_MAX;
		tcp_tx_queue_locked(endpoint,fin_segment);
		tcp_tx_retire_locked(endpoint,0U,&retired);
		check(
			list_queue_empty(&endpoint->retransmit)&&!fin_segment->queued&&
			endpoint->send_bytes==0&&endpoint->bytes_acked_total==sizeof(payload)+24U&&
			endpoint->snd_una==0U,
			"retire a FIN-only sequence-space wrap without payload accounting"
		);
		spinlock_unlock(&endpoint->lock);
	}

	done:
	if(copy)tcp_tx_put(copy);
	tcp_tx_retired_put(&retired);
	if(segment)tcp_tx_put(segment);
	if(syn_segment)tcp_tx_put(syn_segment);
	if(wrap_segment)tcp_tx_put(wrap_segment);
	if(fin_segment)tcp_tx_put(fin_segment);
	if(scaled_syn)tcp_tx_put(scaled_syn);
	if(message_segment)tcp_tx_put(message_segment);
	if(sack_segment)tcp_tx_put(sack_segment);
	if(urgent_segment)tcp_tx_put(urgent_segment);
	if(reassembly)tcp_endpoint_put(reassembly);
	if(scoreboard)tcp_endpoint_put(scoreboard);
	if(reordering)tcp_endpoint_put(reordering);
	if(endpoint)tcp_endpoint_put(endpoint);
	#undef check
	return failed?EIO:0;
}
