/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_DP_H
#define ATH12K_DP_H
#include"hal-srng.h"

#define ATH12K_DP_MAX_TX 6U
#define ATH12K_DP_MAX_PHY 3U
#define ATH12K_DP_MAX_REO 8U
struct ath12k_wmi_caps;
struct ath12k_wmi_resource;

enum ath12k_dp_ring_type{
	ATH12K_DP_IDLE,ATH12K_DP_RELEASE,
	ATH12K_DP_TX,
	ATH12K_DP_COMPLETE=ATH12K_DP_TX+ATH12K_DP_MAX_TX,
	ATH12K_DP_RX_RELEASE=ATH12K_DP_COMPLETE+ATH12K_DP_MAX_TX,
	ATH12K_DP_REINJECT,ATH12K_DP_EXCEPTION,ATH12K_DP_COMMAND,ATH12K_DP_STATUS,
	ATH12K_DP_REO,
	ATH12K_DP_REFILL=ATH12K_DP_REO+ATH12K_DP_MAX_REO,
	ATH12K_DP_RX_MAC,
	ATH12K_DP_RX_ERROR=ATH12K_DP_RX_MAC+ATH12K_DP_MAX_PHY,
	ATH12K_DP_RING_COUNT=ATH12K_DP_RX_ERROR+ATH12K_DP_MAX_PHY,
};

struct ath12k_dp_config{
	uint32_t reo_base,tcl_base,wbm_base;
	uint32_t reo_destination,reo_reinject,reo_exception,reo_command,reo_status;
	uint32_t reo_misc,reo_aging,reo_cookie,tcl,wbm_idle,wbm_release,wbm_complete;
	unsigned num_tx,num_mac,num_error,num_reo,vdevs,peers,tids;
	unsigned tx_complete_entries,rx_release_entries,rx_completion;
	unsigned command_words,command_header,status_words;
	unsigned tx_completion[ATH12K_DP_MAX_TX],tx_rbm[ATH12K_DP_MAX_TX],rx_rbm,idle_rbm;
	void(*wmi_init)(const struct ath12k_dp_config*config,const struct ath12k_wmi_caps*caps,
		struct ath12k_wmi_resource*resource);
};

struct ath12k_dp{
	struct ath12k_pci*ar;
	const struct ath12k_dp_config*config;
	struct ath12k_ring ring[ATH12K_DP_RING_COUNT];
	struct ath12k_dma_buf*banks;
	unsigned num_banks,bank_entries,link_entries;
	uint64_t msi;
	unsigned msi_data,msi_base,msi_count;
	unsigned htt_major,htt_minor;
	bool htt_version;
	bool published,ready;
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
extern int ath12k_htt_ring_command(const struct ath12k_dp*dp,unsigned type,
	void*data,size_t capacity,size_t*length);
#endif
