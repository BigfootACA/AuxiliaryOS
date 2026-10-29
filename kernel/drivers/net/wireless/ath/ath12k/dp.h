/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_DP_H
#define ATH12K_DP_H
#include"hal-srng.h"
#include"packet.h"
#include"rx.h"
#include"tx.h"
#include"trace.h"

#define ATH12K_DP_MAX_TX 6U
#define ATH12K_DP_MAX_PHY 3U
#define ATH12K_DP_MAX_REO 8U
#define ATH12K_DP_PEER_TIDS 17U
struct ath12k_wmi_caps;
struct ath12k_wmi_resource;

struct ath12k_peer_map{
	uint8_t address[6];
	unsigned vdev,id,ast,hash;
	bool mapped;
};

#define ATH12K_HTT_STATS_MAX_MESSAGES 16U
#define ATH12K_HTT_STATS_MAX_BYTES 32768U
struct ath12k_htt_sring{
	uint64_t base;
	uint32_t identity,size,entry_size,available,head_tail,empty_full,prefetch_tail;
};

struct ath12k_htt_stats{
	uint64_t cookie;
	unsigned messages,bytes,records,status,type;
	bool pending,done;
};

struct ath12k_reo_result{
	unsigned number;
	int error;
	bool pending,done;
	uint32_t words[26];
};

enum ath12k_dp_ring_type{
	ATH12K_DP_IDLE,ATH12K_DP_RELEASE,
	ATH12K_DP_TX,
	ATH12K_DP_COMPLETE=ATH12K_DP_TX+ATH12K_DP_MAX_TX,
	ATH12K_DP_RX_RELEASE=ATH12K_DP_COMPLETE+ATH12K_DP_MAX_TX,
	ATH12K_DP_REINJECT,ATH12K_DP_EXCEPTION,ATH12K_DP_COMMAND,ATH12K_DP_STATUS,
	ATH12K_DP_REO,
	ATH12K_DP_REFILL=ATH12K_DP_REO+ATH12K_DP_MAX_REO,
	ATH12K_DP_MON_STATUS,
	ATH12K_DP_RX_MAC=ATH12K_DP_MON_STATUS+ATH12K_DP_MAX_PHY,
	ATH12K_DP_RX_ERROR=ATH12K_DP_RX_MAC+ATH12K_DP_MAX_PHY,
	ATH12K_DP_RING_COUNT=ATH12K_DP_RX_ERROR+ATH12K_DP_MAX_PHY,
};

struct ath12k_dp_config{
	uint32_t reo_base,tcl_base,wbm_base;
	uint32_t reo_destination,reo_reinject,reo_exception,reo_command,reo_status;
	uint32_t reo_misc,reo_aging,reo_cookie,tcl,wbm_idle,wbm_release,wbm_complete;
	unsigned num_tx,num_mac,num_error,num_reo,vdevs,peers,tids;
	unsigned tx_complete_entries,rx_release_entries,rx_completion;
	unsigned rx_buffers,rx_buffer_size,rx_mac_entries;
	unsigned tx_buffers,tx_buffer_size,tx_banks;
	uint32_t tx_bank_base;
	const struct ath12k_rx_layout*rx_layout;
	unsigned command_words,command_header,status_words,status_header;
	unsigned tx_completion[ATH12K_DP_MAX_TX],tx_rbm[ATH12K_DP_MAX_TX],rx_rbm,idle_rbm;
	void(*wmi_init)(const struct ath12k_dp_config*config,const struct ath12k_wmi_caps*caps,
		struct ath12k_wmi_resource*resource);
};

struct ath12k_dp{
	struct ath12k_pci*ar;
	const struct ath12k_dp_config*config;
	struct ath12k_ring ring[ATH12K_DP_RING_COUNT];
	struct ath12k_dma_buf*banks;
	struct ath12k_dma_buf reorder[16*ATH12K_DP_PEER_TIDS];
	unsigned num_reorder;
	struct ath12k_reo_result replay_result,queue_result;
	uint64_t reo_unmatched;
	struct ath12k_packets*rx,*tx;
	struct ath12k_tx_owner{
		unsigned ring,length,bank,cipher;
		struct ath12k_frame_trace trace;
	}*tx_owner;
	unsigned num_banks,bank_entries,link_entries;
	uint64_t msi;
	unsigned msi_data,msi_base,msi_count;
	unsigned htt_major,htt_minor;
	unsigned rx_posted,rx_cursor,rx_errors_logged,rx_decode_logged;
	uint64_t rx_pending[ATH12K_DP_RING_COUNT],rx_packets,rx_dropped;
	uint64_t rx_ring[ATH12K_DP_RING_COUNT],rx_format[4],rx_tid[ATH12K_DP_PEER_TIDS];
	uint64_t rx_observed[4][2][3][4];
	uint64_t rx_reo_errors[32],rx_rxdma_errors[32],rx_release_other,rx_null_recovered;
	uint64_t rx_error_codes[32],rx_error_other;
	uint64_t tx_banks,tx_queued,tx_completed,tx_acked,tx_failed,tx_fw_completed;
	uint64_t tx_reasons[2][ATH12K_TX_REASONS],tx_reported,tx_report_queued,tx_report_deadline;
	uint32_t tx_bank_config[64];
	unsigned tx_logged[12];
	struct ath12k_trace_budget tx_network;
	unsigned tx_posted,tx_cursor,tx_complete_cursor;
	void(*receive)(void*context,const struct ath12k_rx_info*info);
	void*receive_context;
	bool htt_version;
	bool published,ready,rx_active;
};

extern const struct ath12k_dp_config ath12k_dp_wcn7850,ath12k_dp_wcn7860;
extern int ath12k_dp_link_entries(const struct ath12k_dp_config*config,unsigned*entries);
extern int ath12k_dp_layout(const struct ath12k_dp_config*config,unsigned type,
	struct ath12k_ring_layout*layout,unsigned*entries);
/* Failed allocation/retirement can retain the owner for reset-time cleanup. */
extern int ath12k_dp_alloc(struct ath12k_pci*ar,struct ath12k_dp**owner);
extern int ath12k_dp_free(struct ath12k_dp**owner,bool dma_stopped);
extern int ath12k_dp_program(struct ath12k_dp*dp,uint64_t msi,unsigned data,unsigned base,unsigned count);
extern int ath12k_htt_version_request(void*data,size_t capacity,size_t*length);
extern int ath12k_htt_event(struct ath12k_dp*dp,const void*data,size_t length);
extern int ath12k_htt_peer_event(const void*data,size_t length,struct ath12k_peer_map*peer);
extern int ath12k_dp_reorder(struct ath12k_dp*dp,unsigned tid,dma_addr_t*address);
extern int ath12k_dp_replay(struct ath12k_dp*dp,dma_addr_t address,bool enable,unsigned*number);
extern int ath12k_dp_replay_status(struct ath12k_dp*dp,unsigned number);
extern int ath12k_dp_queue_stats(struct ath12k_dp*dp,dma_addr_t address,unsigned*number);
extern int ath12k_dp_queue_status(struct ath12k_dp*dp,unsigned number,struct ath12k_reo_result*out);
extern int ath12k_htt_sring_request(unsigned pdev,uint64_t cookie,
	void*data,size_t capacity,size_t*length);
extern int ath12k_htt_stats_request(unsigned pdev,unsigned type,uint64_t cookie,
	void*data,size_t capacity,size_t*length);
extern int ath12k_htt_stats_event(struct ath12k_htt_stats*stats,const void*data,size_t length,
	void(*receive)(void*context,unsigned tag,const void*data,size_t length),void*context);
extern int ath12k_htt_sring_event(struct ath12k_htt_stats*stats,const void*data,size_t length,
	void(*receive)(void*context,const struct ath12k_htt_sring*ring),void*context);
extern int ath12k_htt_ring_command(const struct ath12k_dp*dp,unsigned type,
	void*data,size_t capacity,size_t*length);
extern int ath12k_htt_rx_filter(const struct ath12k_dp*dp,unsigned mac,
	void*data,size_t capacity,size_t*length);
/* RX callbacks run under the transport lock and copy data before returning. */
extern int ath12k_dp_rx_start(struct ath12k_dp*dp);
extern int ath12k_dp_rx_poll(struct ath12k_dp*dp,uint64_t now);
extern int ath12k_dp_tx_bank(struct ath12k_dp*dp,unsigned bank);
extern int ath12k_dp_tx(struct ath12k_dp*dp,const struct ath12k_tx_request*request,
	const void*data,size_t length);
extern int ath12k_dp_tx_poll(struct ath12k_dp*dp);
#endif
