/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_RADIO_H
#define ATH12K_RADIO_H
struct ath12k_pci;
struct ath12k_wmi_radio_caps;
struct ath12k_wmi_reg_domain;
struct ieee80211_channel;
extern int ath12k_reg_channels(const struct ath12k_wmi_radio_caps*mac,
	const struct ath12k_wmi_reg_domain*domain,struct ieee80211_channel*channels,unsigned*count,bool indoor);
struct ath12k_radio;
extern int ath12k_radio_schedule(struct ath12k_pci*ar);
extern void ath12k_radio_quiesce(struct ath12k_pci*ar);
extern int ath12k_radio_stop(struct ath12k_pci*ar);
#endif
