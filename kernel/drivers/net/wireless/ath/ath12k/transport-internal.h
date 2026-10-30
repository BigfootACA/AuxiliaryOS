/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_TRANSPORT_INTERNAL_H
#define ATH12K_TRANSPORT_INTERNAL_H
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/core/skbuff.h>
#include<kernel/time/timer.h>
#include"pci.h"
#include"hal-srng.h"
#include"transport.h"
#include"wmi.h"
#include"wmi-control.h"
#include"dp.h"
#include"wmi-stats.h"

#define ATH12K_CE_MAX 16U
#define ATH12K_HTC_MAX_EP 32U
#define ATH12K_HTC_CONTROL 1U
#define ATH12K_HTC_WMI 0x100U
#define ATH12K_HTC_HTT 0x300U
#define ATH12K_EVENT_LIMIT 256U

enum ath12k_transport_state{
	ATH12K_TRANSPORT_NEW,ATH12K_TRANSPORT_INI,ATH12K_TRANSPORT_CFG,
	ATH12K_TRANSPORT_MODE,ATH12K_TRANSPORT_HTC_READY,ATH12K_TRANSPORT_HTT,
	ATH12K_TRANSPORT_WMI,ATH12K_TRANSPORT_SERVICE,ATH12K_TRANSPORT_INIT,
	ATH12K_TRANSPORT_ECHO_PRE,ATH12K_TRANSPORT_VERSION,ATH12K_TRANSPORT_ECHO_VERSION,
	ATH12K_TRANSPORT_RX_RINGS,ATH12K_TRANSPORT_RX_FILTER,ATH12K_TRANSPORT_ECHO_RX,
	ATH12K_TRANSPORT_READY,
	ATH12K_TRANSPORT_STOPPED,
};

struct ath12k_ce_pipe{
	struct ath12k_ring tx,rx,status;
	struct ath12k_dma_buf*txbuf,*rxbuf;
	uint64_t submitted,completed;
};

struct ath12k_htc_endpoint{
	unsigned service,max_tx,pipe,credits,limit;
	uint8_t sequence;
	bool connected,flow;
};

struct ath12k_transport{
	struct ath12k_pci*ar;
	const struct ath12k_ce_config*config;
	mutex lock;
	mutex command_lock;
	completion command_done;
	struct ath12k_wmi_expect reply;
	struct ath12k_packets*management;
	int command_result;
	bool command_pending,probe_wait,diagnostic,ring_dma;
	bool census_enabled;
	unsigned raw_ce,raw_htc,dma_snapshots,command_traces;
	struct ath12k_t2h_count{
		uint64_t received,handled,discarded,errors,first,last;
		unsigned min_length,max_length;
		bool unhandled;
	}t2h[256];
	uint64_t endpoint_received[ATH12K_HTC_MAX_EP],htc_short,htc_invalid;
	struct ath12k_htt_stats census_stats[3];
	uint64_t census_deadline[3],census_started,census_next,wmi_stats_deadline;
	unsigned census_phase,census_pdev,census_records[3],census_unknown[3];
	uint64_t peer_stats_deadline;
	bool peer_stats_pending,peer_stats_stopped;
	unsigned wmi_stats_seen,wmi_stats_errors,census_late;
	bool wmi_stats_pending,wmi_stats_stopped;
	uint32_t census_errors[4][16];
	unsigned census_error_phase[4],reo_sample,reo_tid,reo_number;
	uint64_t reo_deadline;
	bool reo_stopped;
	unsigned reo_issued;
	struct ath12k_htt_stats sring;
	uint64_t sring_cookies[4],sring_deadline;
	unsigned sring_requests,sring_logged;
	int sring_result;
	uint64_t mgmt_queued,mgmt_completed,mgmt_failed;
	struct ath12k_peer_map peer;
	bool peer_active;
	enum ath12k_transport_state state;
	struct ath12k_ce_pipe pipes[ATH12K_CE_MAX];
	struct ath12k_htc_endpoint endpoint[ATH12K_HTC_MAX_EP];
	struct ath12k_wmi_caps wmi;
	struct ath12k_wmi_reg_domain regulatory[ATH12K_WMI_MAX_PHYS];
	struct ath12k_dp*dp;
	struct sk_buff_head receive;
	unsigned queued,credits,credit_size,max_endpoints,waiting;
	unsigned next_ring,next_mac;
	unsigned probe_cookie;
	unsigned dropped;
	uint64_t polls,htc_received,htc_sent;
	uint64_t msi,deadline,dma_sample;
	unsigned msi_data,msi_base,msi_count;
	bool running,published,htc_ready,service_seen,failed,overflow;
	bool reg_blocked;
};

struct ath12k_transport_cb{unsigned service;};
#define ATH12K_TRANSPORT_CB(_skb) ((struct ath12k_transport_cb*)(_skb)->cb)

/* CE and HTC helpers run with the transport mutex held. */
extern int ath12k_ce_send(struct ath12k_transport*t,unsigned pipe,unsigned endpoint,
	const uint32_t header[2],const void*data,size_t length);
extern int ath12k_htc_send(struct ath12k_transport*t,unsigned service,const void*data,size_t length);
extern int ath12k_htc_receive(struct ath12k_transport*t,const void*data,size_t length);
extern void ath12k_sring_received(void*context,const struct ath12k_htt_sring*ring);
extern int ath12k_service_pipe(const struct ath12k_ce_config*config,unsigned service,
	unsigned direction,unsigned*pipe);
extern int ath12k_ce_alloc(struct ath12k_transport*t);
extern int ath12k_ce_start(struct ath12k_transport*t);
extern int ath12k_ce_poll(struct ath12k_transport*t);
extern int ath12k_ce_free(struct ath12k_transport*t,bool dma_stopped);
extern int ath12k_control_event(struct ath12k_transport*t,const void*data,size_t length,bool*handled);
extern int ath12k_qmi_wlan_ini(struct ath12k_qmi*qmi);
extern int ath12k_qmi_wlan_config(struct ath12k_qmi*qmi,const struct ath12k_ce_config*config);
extern int ath12k_qmi_wlan_mode(struct ath12k_qmi*qmi);
extern void ath12k_census_tick(struct ath12k_transport*t,uint64_t now);
extern void ath12k_census_dump(struct ath12k_transport*t,const char*phase);
extern bool ath12k_census_htt(struct ath12k_transport*t,const void*data,size_t length);
extern bool ath12k_census_wmi(struct ath12k_transport*t,const void*data,size_t length);
#endif
