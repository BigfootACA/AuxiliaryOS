/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_NETWORK_TCP_PRIVATE_H
#define KERNEL_NETWORK_TCP_PRIVATE_H

#define TAG "tcp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<poll.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<kernel/core/atomic.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/poll.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/signal.h>
#include<kernel/net/socket.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/net/tcp.h>
#include<kernel/time/timer.h>

#ifndef IPV6_TCLASS
#define IPV6_TCLASS 67
#endif

#ifndef IP_PMTUDISC_DONT
#define IP_PMTUDISC_DONT 0
#define IP_PMTUDISC_WANT 1
#define IP_PMTUDISC_DO 2
#define IP_PMTUDISC_PROBE 3
#define IP_PMTUDISC_INTERFACE 4
#define IP_PMTUDISC_OMIT 5
#endif
#define TCP_HASH_SIZE        256U
#define TCP_EPHEMERAL_FIRST  32768U
#define TCP_EPHEMERAL_LAST   60999U
#define TCP_BACKLOG_MAX      128U
#define TCP_RECEIVE_BUFFER   (256U*1024U)
#define TCP_SEND_BUFFER      (256U*1024U)
#define TCP_BUFFER_MIN       4096U
#define TCP_BUFFER_MAX       (4U*1024U*1024U)
#define TCP_WINDOW_CLAMP_MIN (TCP_BUFFER_MIN/2U)
#define TCP_INITIAL_RTO_MS   1000U
#define TCP_RTO_MAX_MIN_MS   1000U
#define TCP_RTO_MAX_DEFAULT_MS 120000U
#define TCP_RTO_MIN_DEFAULT_MS 200U
#define TCP_RETRY_SCAN_MS    100U
#define TCP_RESOURCE_PROBE_MS 500U
#define TCP_SYN_RETRIES      6U
#define TCP_DATA_RETRIES     8U
#define TCP_TIME_WAIT_MS     60000U
#define TCP_FIN_WAIT2_MS     60000U
#define TCP_FIN_WAIT2_MAX_SECONDS 120U
#define TCP_ORPHAN_FIN_MS    60000U
#define TCP_DEFER_ACCEPT_TIMEOUT_INIT 1U
#define TCP_DEFER_ACCEPT_TIMEOUT_MAX  120U
#define TCP_PERSIST_MIN_MS   1000U
#define TCP_PERSIST_MAX_MS   60000U
#define TCP_DELAYED_ACK_MS   40U
#define TCP_DELACK_MAX_DEFAULT_MS 200U
#define TCP_TIMEOUT_MIN_MS   2U
#define TCP_QUICKACK_INITIAL 2U
/* as net.ipv4.tcp_invalid_ratelimit of Linux */
#define TCP_ANSWER_ACK_MS    500U
#define TCP_THIN_LINEAR_RETRIES 6U
#define TCP_KEEPIDLE_DEFAULT 7200U
#define TCP_KEEPINTVL_DEFAULT 75U
#define TCP_KEEPCNT_DEFAULT  9U
#define TCP_KEEPIDLE_MAX     32767U
#define TCP_KEEPINTVL_MAX    32767U
#define TCP_KEEPCNT_MAX      127U
#define TCP_SYNCNT_MAX       127U
#define TCP_USER_MSS_MIN     88U
#define TCP_USER_MSS_MAX     32767U
#define TCP_CA_NAME_MAX      16U
#define TCP_WORK_BATCH       64U
#define TCP_HEADER_MIN       20U
#define TCP_RECEIVE_MSS_MIN  88U
#define TCP_WINDOW_SCALE_NONE UINT8_MAX
#define TCP_SACK_BLOCK_MAX   4U
#define TCP_RX_OOO_CHUNKS_MAX 64U
#define TCP_SACK_OPTION_BASE 2U
#define TCP_SACK_BLOCK_LENGTH 8U
#define TCP_REORDERING_DEFAULT 3U
#define TCP_REORDERING_MAX     300U
#define TCP_URG_VALID        0x0100U
#define TCP_URG_NOTYET       0x0200U
#define TCP_URG_READ         0x0400U

typedef struct tcp_endpoint tcp_endpoint;
typedef struct tcp_tx_segment tcp_tx_segment;
typedef struct tcp_rx_chunk tcp_rx_chunk;

typedef struct tcp_sack_block{
	uint32_t left;
	uint32_t right;
}tcp_sack_block;

typedef enum tcp_chrono_type{
	TCP_CHRONO_UNSPEC,
	TCP_CHRONO_BUSY,
	TCP_CHRONO_RWND_LIMITED,
	TCP_CHRONO_SNDBUF_LIMITED,
	TCP_CHRONO_MAX,
}tcp_chrono_type;

struct tcp_tx_segment{
	list node;
	atomic_t refs;
	uint32_t sequence;
	uint32_t end_sequence;
	uint64_t transmit_started_ms;
	uint64_t deadline;
	uint64_t rate_first_tx_ms;
	uint64_t rate_delivered_ms;
	uint64_t rate_transmit_ms;
	unsigned retries;
	unsigned rto_ms;
	uint32_t rate_prior_delivered;
	size_t length;
	size_t payload_length;
	size_t acknowledged_payload;
	uint8_t flags;
	bool queued;
	/* on its way out: loopback brings the ACK back before transmitted is set */
	bool output_begun;
	bool transmitted;
	bool retransmitted;
	bool rtt_sampled;
	bool sacked;
	bool delivered;
	bool corked;
	bool nagle_pending;
	bool output_retry_pending;
	bool rto_retry_pending;
	bool rate_snapshot_valid;
	bool rate_app_limited;
	uint8_t packet[] __attribute__((aligned(4)));
};

struct tcp_rx_chunk{
	list node;
	uint32_t sequence;
	uint32_t sack_generation;
	size_t charge;
	size_t offset;
	size_t length;
	uint8_t data[];
};

struct tcp_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex state_lock;
	mutex receive_lock;
	mutex send_lock;
#ifdef CONFIG_FULL_SELFTEST
	void(*test_linger_wait)(tcp_endpoint*,void*);
	void*test_linger_data;
	uint16_t test_ephemeral_first;
	uint16_t test_ephemeral_attempts;
#endif
	wait_queue read_wait;
	wait_queue write_wait;
	wait_queue accept_wait;
	wait_queue state_wait;
	list_queue receive;
	list_queue out_of_order;
	list_queue retransmit;
	list_queue syn_queue;
	list_queue accept_queue;
	list listener_node;
	tcp_endpoint*table_next;
	tcp_endpoint*listener;
	socket*owner;
	uid_t creator_uid;
	uint64_t bind_id;
	inet_flow flow;
	inet_address bind_address;
	sa_family_t family;
	uint32_t bind_ifindex;
	uint32_t bound_ifindex;
	uint32_t iss;
	uint32_t irs;
	uint32_t snd_una;
	/* after all that is queued; tcp_sent_sequence_locked() is after what was sent */
	uint32_t snd_nxt;
	uint32_t rcv_nxt;
	uint32_t receive_rtt_sequence;
	uint32_t snd_wnd;
	uint32_t snd_wl1;
	uint32_t snd_wl2;
	uint32_t recovery_point;
	uint32_t reordering;
	uint32_t urgent_sequence;
	uint32_t duplicate_sack_generation;
	tcp_sack_block duplicate_sack;
	uint32_t receive_sack_generation;
	size_t receive_bytes;
	size_t receive_charge;
	size_t out_of_order_bytes;
	size_t out_of_order_charge;
	size_t out_of_order_chunks;
	size_t receive_limit;
	size_t window_clamp;
	size_t send_bytes;
	size_t send_limit;
	uint32_t notsent_lowat;
	size_t notsent_bytes;
	size_t sacked_bytes;
	size_t path_mss;
	size_t user_mss;
	size_t local_mss;
	size_t peer_mss;
	size_t receive_mss;
	size_t receive_last_segment;
	size_t congestion_window;
	size_t slow_start_threshold;
	size_t congestion_acked;
	uint64_t bytes_acked_total;
	uint64_t bytes_received_total;
	uint64_t bytes_sent_total;
	uint64_t bytes_retrans_total;
	uint64_t rate_first_tx_ms;
	uint64_t rate_delivered_ms;
	uint32_t segments_in;
	uint32_t segments_out;
	uint32_t data_segments_in;
	uint32_t data_segments_out;
	uint32_t delivered_segments;
	uint32_t rate_delivered;
	uint32_t rate_interval_us;
	uint32_t rate_app_limited_until;
	uint32_t dsack_dups;
	uint32_t reordering_events;
	uint32_t out_of_order_segments;
	unsigned duplicate_acks;
	uint64_t last_data_sent_ms;
	uint64_t last_data_received_ms;
	uint64_t last_ack_received_ms;
	uint64_t receive_rtt_started_ms;
	uint64_t rto_recovery_started_ms;
	uint64_t chrono_started_ms;
	uint64_t chrono_time_ms[TCP_CHRONO_MAX-1];
	uint64_t state_deadline;
	uint64_t fin_retry_deadline;
	uint64_t persist_started_ms;
	uint64_t persist_deadline;
	uint64_t ack_deadline;
	uint64_t defer_deadline;
	uint64_t keepalive_deadline;
	uint64_t keepalive_last_activity_ms;
	uint64_t answer_ack_ms;
	unsigned backlog;
	unsigned syn_count;
	unsigned accept_count;
	unsigned send_waiters;
	unsigned output_retry_count;
	unsigned persist_rto_ms;
	unsigned persist_probes;
	unsigned persist_backoff;
	unsigned keepalive_idle;
	unsigned keepalive_interval;
	unsigned keepalive_count;
	unsigned keepalive_probes;
	unsigned syn_retries;
	uint8_t defer_accept_retries;
	unsigned user_timeout_ms;
	unsigned rto_ms;
	unsigned rto_backoff;
	unsigned rto_max_ms;
	unsigned rto_min_ms;
	unsigned delack_max_ms;
	uint32_t rto_recovery_point;
	uint32_t total_rto_time_ms;
	uint32_t srtt_us;
	uint32_t rttvar_us;
	uint32_t min_rtt_us;
	uint32_t receive_rtt_us;
	int linger2;
	unsigned total_retransmits;
	uint16_t total_rto;
	uint16_t total_rto_recoveries;
	uint16_t urgent_data;
	int error;
	tcp_chrono_type chrono_type;
	uint8_t state;
	uint8_t hop_limit;
	uint8_t tos;
	uint8_t traffic_class;
	uint8_t pmtudisc;
	uint8_t quickack;
	uint8_t snd_wscale;
	uint8_t rcv_wscale;
	bool bound;
	bool registered;
	bool reuse_address;
	bool reuse_port;
	bool dont_route;
	bool nodelay;
	bool thin_lto;
	bool recvmsg_inq;
	bool fastopen_no_cookie;
	bool cork;
	bool keepalive;
	bool v6_only;
	bool connect_ready;
	/* no connect() told yet how the connection it began went */
	bool connecting;
	bool read_shutdown;
	bool write_shutdown;
	bool peer_fin;
	bool fin_pending;
	bool fin_sent;
	bool fin_acked;
	bool persist_active;
	bool persist_probe_pending;
	bool defer_accept_pending;
	bool ack_pending;
	bool nagle_flush_pending;
	/* atomic: the timer found send_lock taken and waits for tcp_send_unlock() */
	bool timer_deferred;
	bool receive_rtt_measure_active;
	bool rate_measure_active;
	bool rate_app_limited;
	bool rate_app_limited_active;
	bool fast_recovery;
	bool rto_recovery_active;
	bool on_syn_queue;
	bool on_accept_queue;
	bool released;
	bool closed;
	bool window_scale_enabled;
	bool sack_enabled;
	bool duplicate_sack_valid;
};

extern spinlock tcp_table_lock;
extern tcp_endpoint*tcp_table[TCP_HASH_SIZE];
extern wait_queue tcp_timer_wait;
extern task*tcp_timer_task;

extern bool tcp_seq_before(uint32_t first,uint32_t second);
extern bool tcp_seq_after(uint32_t first,uint32_t second);
extern bool tcp_seq_between(uint32_t value,uint32_t first,uint32_t last);
extern uint32_t tcp_outstanding_locked(const tcp_endpoint*endpoint);
extern uint32_t tcp_inflight_locked(const tcp_endpoint*endpoint);
extern tcp_tx_segment*tcp_first_unsacked_locked(tcp_endpoint*endpoint);
extern tcp_tx_segment*tcp_first_unsent_locked(tcp_endpoint*endpoint);
extern bool tcp_highest_sacked_locked(
	const tcp_endpoint*endpoint,uint32_t*sequence
);
extern void tcp_segment_delivered_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
);
extern void tcp_segment_delivered_time_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now
);
extern void tcp_rate_segment_sent_time_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now,bool restart
);
extern void tcp_rate_check_app_limited_locked(tcp_endpoint*endpoint);
extern uint64_t tcp_delivery_rate_locked(const tcp_endpoint*endpoint);
extern void tcp_reordering_record_locked(
	tcp_endpoint*endpoint,uint32_t low_sequence,uint32_t high_sequence
);
extern void tcp_sack_clear_locked(tcp_endpoint*endpoint);
extern uint32_t tcp_peer_window_locked(const tcp_endpoint*endpoint,uint16_t window);
extern size_t tcp_effective_mss_locked(const tcp_endpoint*endpoint);
extern void tcp_output_account_locked(tcp_endpoint*endpoint,size_t payload);
extern void tcp_retransmit_account_locked(tcp_endpoint*endpoint,tcp_tx_segment*segment);
extern bool tcp_output_error_retryable(int error);
extern size_t tcp_initial_congestion_window(size_t mss);
extern size_t tcp_recovery_add_locked(const tcp_endpoint*endpoint,size_t value,size_t increase);
extern void tcp_recovery_reset_locked(tcp_endpoint*endpoint);
extern void tcp_congestion_reset_locked(tcp_endpoint*endpoint);
extern void tcp_congestion_ack_locked(tcp_endpoint*endpoint,uint32_t acked);
extern void tcp_congestion_timeout_locked(tcp_endpoint*endpoint);
extern void tcp_rto_account_locked(tcp_endpoint*endpoint,uint64_t now);
extern void tcp_rto_recovery_finish_locked(tcp_endpoint*endpoint,uint64_t now);
extern uint32_t tcp_rto_time_locked(const tcp_endpoint*endpoint,uint64_t now);
extern void tcp_chrono_refresh_locked(tcp_endpoint*endpoint,uint64_t now);
extern uint64_t tcp_chrono_time_us_locked(
	const tcp_endpoint*endpoint,tcp_chrono_type type,uint64_t now
);
extern bool tcp_duplicate_ack_locked(
	const tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t data_length
);
extern tcp_tx_segment*tcp_duplicate_ack_update_locked(tcp_endpoint*endpoint);
extern uint32_t tcp_sent_sequence_locked(const tcp_endpoint*endpoint);
extern uint32_t tcp_acceptable_sequence_locked(const tcp_endpoint*endpoint);
extern bool tcp_send_window_allows_locked(
	const tcp_endpoint*endpoint,uint32_t sequence_length
);
extern void tcp_persist_stop_locked(tcp_endpoint*endpoint);
extern void tcp_persist_start_locked(tcp_endpoint*endpoint);
extern void tcp_persist_probe_locked(tcp_endpoint*endpoint);
extern bool tcp_persist_probe_result_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,uint64_t now,int error
);
extern bool tcp_persist_timeout_expired_locked(const tcp_endpoint*endpoint,uint64_t now);
extern uint64_t tcp_persist_clamp_deadline_locked(const tcp_endpoint*endpoint,uint64_t now,unsigned delay_ms);
extern bool tcp_keepalive_state_locked(const tcp_endpoint*endpoint);
extern void tcp_keepalive_touch_locked(tcp_endpoint*endpoint,uint64_t now);
extern bool tcp_keepalive_probe_result_locked(
	tcp_endpoint*endpoint,uint64_t expected_activity,
	uint64_t expected_deadline,uint64_t now,int error
);
extern unsigned tcp_rto_backoff_locked(const tcp_endpoint*endpoint,unsigned current_ms);
extern void tcp_rtt_sample_locked(tcp_endpoint*endpoint,uint32_t sample_us);
extern unsigned tcp_retransmit_advance_rto_locked(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment
);
extern unsigned tcp_delayed_ack_timeout_locked(const tcp_endpoint*endpoint);
extern bool tcp_ack_schedule_locked(
	tcp_endpoint*endpoint,uint8_t flags,bool accepted_data,
	bool out_of_order,bool promoted_data
);
extern uint64_t tcp_timer_deadline_locked(const tcp_endpoint*endpoint,uint64_t now);
extern void tcp_send_unlock(tcp_endpoint*endpoint);
extern unsigned tcp_timer_wait_delay_ms(uint64_t now,uint64_t next_deadline,size_t due_count);
extern uint64_t tcp_resource_probe_deadline(uint64_t now);
extern unsigned tcp_retransmit_limit_locked(const tcp_endpoint*endpoint);
extern bool tcp_retransmission_expired_locked(
	const tcp_endpoint*endpoint,const tcp_tx_segment*segment,uint64_t now
);
extern bool tcp_keepalive_expired_locked(
	const tcp_endpoint*endpoint,uint64_t now
);
extern bool tcp_keepalive_reset_locked(const tcp_endpoint*endpoint,uint64_t now);
extern uint64_t tcp_fin_wait2_timeout_ms_locked(const tcp_endpoint*endpoint);
extern bool tcp_fin_wait2_reset_locked(const tcp_endpoint*endpoint);
extern uint8_t tcp_defer_accept_retries(int seconds);
extern unsigned tcp_defer_accept_seconds(uint8_t retries);
extern unsigned tcp_port_hash(in_port_t port);
extern uint32_t tcp_owner_ifindex(const tcp_endpoint*endpoint);
extern int tcp_ifindex_merge(uint32_t first,uint32_t second,uint32_t*out);
extern int tcp_endpoint_ifindex_locked(const tcp_endpoint*endpoint,uint32_t*out);
extern bool tcp_address_overlap(const inet_address*first,const inet_address*second);
extern bool tcp_binding_ipv4_address(
	const inet_address*address,bool v6_only,inet_address*ipv4
);
extern bool tcp_binding_ipv6_address(const inet_address*address,inet_address*ipv6);

extern bool tcp_binding_overlap(
	const inet_address*first,bool first_v6_only,
	const inet_address*second,bool second_v6_only
);
extern bool tcp_binding_wire_address(
	const tcp_endpoint*endpoint,sa_family_t family,inet_address*address
);
extern int tcp_flow_normalize_locked(const tcp_endpoint*endpoint,inet_flow*flow);
extern uint32_t tcp_flow_hash(const inet_flow*flow,uint32_t ifindex);
extern tcp_endpoint*tcp_endpoint_get(tcp_endpoint*endpoint);
extern tcp_tx_segment*tcp_tx_get(tcp_tx_segment*segment);
extern void tcp_tx_put(tcp_tx_segment*segment);
extern void tcp_rx_free(tcp_rx_chunk*chunk);
extern void tcp_endpoint_put(tcp_endpoint*endpoint);
extern tcp_endpoint*tcp_endpoint_new(socket*owner,sa_family_t family);
extern void tcp_owner_state_locked(tcp_endpoint*endpoint,socket_state state);
extern void tcp_owner_error_locked(tcp_endpoint*endpoint,int error);
extern int tcp_take_error_locked(tcp_endpoint*endpoint);
extern void tcp_wake_all_locked(tcp_endpoint*endpoint);
extern bool tcp_table_detach_locked(tcp_endpoint*endpoint);
extern void tcp_table_insert_locked(tcp_endpoint*endpoint);
extern void tcp_table_remove(tcp_endpoint*endpoint);
extern bool tcp_bind_conflict_locked(
	const tcp_endpoint*endpoint,const inet_address*address,in_port_t port,
	uint32_t ifindex,bool allow_reuse
);
extern int tcp_bind_port_locked(
	tcp_endpoint*endpoint,const inet_address*address,in_port_t requested,
	uint32_t ifindex,bool allow_reuse
);
extern int tcp_autobind(tcp_endpoint*endpoint,uint32_t ifindex);
extern uint32_t tcp_new_isn(const inet_flow*flow);
extern uint32_t tcp_isn_compute_keyed(
	const inet_flow*flow,const uint64_t key[2],uint64_t now,uint32_t nonce
);
extern uint8_t tcp_receive_scale_locked(const tcp_endpoint*endpoint);
extern size_t tcp_receive_window_bytes_locked(const tcp_endpoint*endpoint);
extern uint16_t tcp_syn_receive_window_locked(const tcp_endpoint*endpoint);
extern uint16_t tcp_receive_window_locked(const tcp_endpoint*endpoint);
extern bool tcp_sequence_in_receive_window_locked(
	const tcp_endpoint*endpoint,uint32_t sequence
);
extern size_t tcp_rx_queue_out_of_order_locked(
	tcp_endpoint*endpoint,tcp_rx_chunk*chunk,uint32_t sequence,size_t length,
	tcp_sack_block*duplicate
);
extern void tcp_input_account_locked(tcp_endpoint*endpoint,size_t payload);
extern void tcp_receive_mss_reset_locked(tcp_endpoint*endpoint);
extern void tcp_receive_mss_update_locked(
	tcp_endpoint*endpoint,size_t payload,uint8_t flags
);
extern void tcp_receive_rtt_reset_locked(tcp_endpoint*endpoint);
extern void tcp_receive_rtt_measure_locked(tcp_endpoint*endpoint,uint64_t now);
extern size_t tcp_rx_promote_locked(tcp_endpoint*endpoint);
extern void tcp_dsack_record_locked(
	tcp_endpoint*endpoint,uint32_t left,uint32_t right
);
extern size_t tcp_sack_blocks_locked(
	tcp_endpoint*endpoint,tcp_sack_block*blocks,size_t capacity,
	uint32_t*generation
);
extern tcp_tx_segment*tcp_segment_new(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,const void*data,size_t data_length
);
extern tcp_tx_segment*tcp_segment_new_scaled(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t window_scale,
	const void*data,size_t data_length
);
extern tcp_tx_segment*tcp_segment_new_message(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,const socket_message*message,
	size_t message_offset,size_t data_length
);
extern tcp_tx_segment*tcp_segment_append_message(
	const inet_flow*flow,const tcp_tx_segment*prefix,
	uint32_t acknowledgement,uint8_t flags,uint16_t window,
	const socket_message*message,size_t message_offset,size_t data_length
);
extern tcp_tx_segment*tcp_segment_new_sack(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,const tcp_sack_block*blocks,size_t count
);
extern void tcp_tx_queue_locked(tcp_endpoint*endpoint,tcp_tx_segment*segment);
extern bool tcp_tx_replace_tail_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*old_tail,
	tcp_tx_segment*replacement,size_t appended
);
extern void tcp_tx_mark_transmitted_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
);
extern void tcp_tx_mark_transmitted(tcp_endpoint*endpoint,tcp_tx_segment*segment);
extern void tcp_tx_initial_output_result_locked(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,int error
);
extern void tcp_tx_initial_output_result(
	tcp_endpoint*endpoint,tcp_tx_segment*segment,int error
);
extern void tcp_ack_sent(
	tcp_endpoint*endpoint,uint32_t acknowledgement,uint32_t sack_generation
);
extern void tcp_control_ack_sent(
	tcp_endpoint*endpoint,uint32_t acknowledgement,uint32_t sack_generation
);
extern void tcp_ack_output_failed(
	tcp_endpoint*endpoint,uint32_t acknowledgement,int error
);
extern void tcp_segment_ack_sent(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment
);
extern int tcp_flush_corked(tcp_endpoint*endpoint);
extern int tcp_flush_corked_locked(tcp_endpoint*endpoint);
extern void tcp_tx_retire_locked(
	tcp_endpoint*endpoint,uint32_t acknowledgement,list_queue*retired
);

extern void tcp_tx_retired_put(list_queue*retired);
extern bool tcp_exact_match_locked(
	const tcp_endpoint*endpoint,const inet_flow*flow,uint32_t ifindex
);
extern bool tcp_tuple_conflict_locked(
	const tcp_endpoint*endpoint,const inet_flow*flow,uint32_t ifindex
);
extern bool tcp_listener_ifindex_conflict_locked(
	const tcp_endpoint*endpoint,uint32_t ifindex
);
extern bool tcp_listener_conflict_locked(const tcp_endpoint*endpoint);
extern tcp_endpoint*tcp_lookup_exact(const inet_flow*flow,uint32_t ifindex);
extern tcp_endpoint*tcp_lookup_listener(const inet_flow*flow,uint32_t ifindex);
extern size_t tcp_parse_mss(const uint8_t*options,size_t length,size_t fallback);
extern uint8_t tcp_parse_window_scale(const uint8_t*options,size_t length);
extern bool tcp_parse_sack_permitted(const uint8_t*options,size_t length);
extern size_t tcp_parse_sack_blocks(
	const uint8_t*options,size_t length,tcp_sack_block*blocks,size_t capacity
);
extern size_t tcp_sack_update_locked(
	tcp_endpoint*endpoint,uint32_t acknowledgement,
	const tcp_sack_block*blocks,size_t count
);
extern void tcp_urgent_update_locked(
	tcp_endpoint*endpoint,uint32_t sequence,uint16_t pointer,
	const uint8_t*data,size_t length
);
extern bool tcp_urgent_at_mark_locked(const tcp_endpoint*endpoint);
extern bool tcp_reset_acceptable_locked(
	const tcp_endpoint*endpoint,uint32_t sequence
);
extern void tcp_tx_detach_all_locked(tcp_endpoint*endpoint,list_queue*detached);
extern bool tcp_child_unlink(tcp_endpoint*child);
extern bool tcp_child_accept_ready(tcp_endpoint*child);
extern void tcp_endpoint_abort(tcp_endpoint*endpoint,int error);
extern void tcp_enter_time_wait_locked(tcp_endpoint*endpoint);
extern void tcp_ack_update_locked(
	tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint16_t window,list_queue*retired,bool*close_now,
	tcp_tx_segment**retransmit
);
extern int tcp_passive_open(
	tcp_endpoint*listener,const inet_flow*flow,uint32_t sequence,
	uint16_t window,size_t peer_mss,uint8_t peer_wscale,bool peer_sack_permitted
);

extern int tcp_send_reset(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,size_t sequence_length
);
extern int tcp_input_endpoint(
	tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t peer_mss,uint8_t peer_wscale,
	bool peer_sack_permitted,
	const tcp_sack_block*peer_sack_blocks,size_t peer_sack_count,
	uint16_t urgent_pointer,const uint8_t*data,size_t data_length,size_t gro_size
);
extern int tcp_segment_output(
	const inet_flow*flow,const tcp_tx_segment*segment,uint8_t hop_limit,
	bool nonblock,bool dont_route
);
extern int tcp_tx_output(
	tcp_endpoint*endpoint,const inet_flow*flow,tcp_tx_segment*segment,
	uint8_t hop_limit,bool nonblock,bool dont_route
);
extern int tcp_retransmit_snapshot(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment,
	tcp_tx_segment**copy,inet_flow*flow,uint8_t*hop_limit,bool*dont_route
);
extern int tcp_retransmit_output(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
);
extern int tcp_control_output(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t hop_limit,
	bool dont_route
);
extern int tcp_control_output_sack(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint16_t window,const tcp_sack_block*blocks,size_t count,
	uint8_t hop_limit,bool dont_route
);
extern int tcp_set_bound_ifindex(socket*sock,uint32_t ifindex);
extern int tcp_bind(socket*sock,const socket_address*address);

extern int tcp_getname(socket*sock,socket_address*address,bool peer);
extern int tcp_connect(socket*sock,const socket_address*address,int flags);
extern int tcp_listen(socket*sock,int backlog);
extern int tcp_accept(socket*sock,socket*accepted,int flags,socket_address*peer);
extern size_t tcp_send_available_locked(const tcp_endpoint*endpoint);
extern size_t tcp_notsent_bytes_locked(const tcp_endpoint*endpoint);
extern bool tcp_notsent_lowat_ready_locked(const tcp_endpoint*endpoint);
extern bool tcp_notsent_lowat_poll_ready_locked(const tcp_endpoint*endpoint);
extern bool tcp_send_cork_locked(
	const tcp_endpoint*endpoint,int flags,size_t length,size_t mss,
	bool pending
);
extern bool tcp_send_nagle_locked(
	const tcp_endpoint*endpoint,int flags,size_t length,size_t mss,
	bool pending
);
extern bool tcp_nagle_flush_ready_locked(const tcp_endpoint*endpoint);
extern int tcp_flush_nagle(tcp_endpoint*endpoint);
extern int tcp_flush_nagle_locked(tcp_endpoint*endpoint);
extern size_t tcp_receive_target(socket*sock,size_t length,bool waitall);
extern bool tcp_receive_window_update_locked(
	tcp_endpoint*endpoint,uint16_t previous
);
extern int tcp_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int tcp_recvmsg(socket*sock,socket_message*message,size_t*received);

extern int tcp_send_fin(tcp_endpoint*endpoint);
extern int tcp_release(socket*sock);
extern int tcp_shutdown(socket*sock,int how);
extern uint32_t tcp_poll(socket*sock,poll_table*table);
extern int tcp_ioctl(
	socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
	intn_t*result
);
extern int tcp_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
);
extern int tcp_option_write_int(
	socket_buffer*value,socklen_t*length,int number
);
extern int tcp_option_write_info(
	socket_buffer*value,socklen_t*length,const struct tcp_info*info
);
extern int tcp_congestion_get(socket_buffer*value,socklen_t*length);
extern uint32_t tcp_info_elapsed_ms(uint64_t now,uint64_t event);
extern void tcp_info_snapshot_locked(
	const tcp_endpoint*endpoint,struct tcp_info*info
);

extern int tcp_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
);
extern int tcp_timer_worker(void*arg);

#endif
