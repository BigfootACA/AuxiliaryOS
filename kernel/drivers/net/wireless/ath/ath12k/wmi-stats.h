/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_WMI_STATS_H
#define ATH12K_WMI_STATS_H
#include"wmi-control.h"

struct ath12k_wmi_stats{
	unsigned id,pdev,num_pdev,num_vdev,trailing_bytes;
	uint32_t pdev_words[3][44],vdev_words[4][41];
};

struct ath12k_wmi_peer_stats{
	unsigned vdev,more;
	uint32_t words[26];
};

extern int ath12k_wmi_stats_request(struct ath12k_wmi_command*command,unsigned pdev);
extern int ath12k_wmi_stats_event(const void*data,size_t length,struct ath12k_wmi_stats*out);
extern int ath12k_wmi_peer_stats_request(struct ath12k_wmi_command*command,unsigned vdev,const uint8_t address[6]);
extern int ath12k_wmi_peer_stats_event(const void*data,size_t length,struct ath12k_wmi_peer_stats*out);
#endif
