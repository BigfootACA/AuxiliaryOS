/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WIRELESS_PEER_H
#define _WIRELESS_PEER_H
#include<kernel/net/mac80211_hwsim.h>
#include"../../network/mac80211/ieee80211_i.h"

struct wireless_peer{
	struct hwsim_radio*radio;
	uint8_t addr[6],station[6];
	unsigned probes,auths,assocs,data;
	bool authenticated,associated,ignore_auth,reject_auth,ignore_assoc;
	bool wmm,wmm_requested;
	uint16_t seq,assoc_capability;
	bool privacy;
	struct ieee80211_key key;
	bool secure,handshake,msg4_protected;
	unsigned msg4_retries;
	bool msg4_retry_protected;
	uint8_t m3_replay[8];
	completion handshake_done,handshake_retry_done;
	uint8_t pmk[32],anonce[32],snonce[32],ptk[64];
	uint8_t replay[8];
	uint8_t gtk[32];
	/* Legacy group cipher: 0 none, 1 mixed CCMP/TKIP, 2 TKIP only, 3 mixed requiring PMF. */
	unsigned tkip;
	completion group_done;
	/* Michael MIC failure reports with a valid MIC. */
	unsigned mic_reports;
	completion mic_report_done;
	/* M2 replies to a forged M1 after the four-way handshake finished. */
	unsigned late_m2;
	completion late_m2_done;
	/* A PTK rekey keeps the old TK until M4 arrives under it. */
	bool rekeying;
	struct ieee80211_key rekey_key;
	unsigned ptk_rekeys;
	completion rekey_done;
	unsigned handshake_stage;
	bool sae_mode,sha256,h2e,token_mode,bad_token,tamper;
	unsigned group_stage;
	uint8_t token[16];
	crypto_sae*sae;
	struct ieee80211_key igtk;
	struct ieee80211_key bigtk;
	uint8_t sae_confirm[34];
	uint8_t pmkid[16],station_ie[64];
	size_t station_ie_len;
};
extern struct wireless_peer*wireless_peer_create(void);
extern struct wireless_peer*wireless_peer_create_secure(void);
extern void wireless_peer_destroy(struct wireless_peer*peer);
extern int wireless_peer_send(struct wireless_peer*peer,const uint8_t*data,size_t len);
/* An unauthenticated M1 with a fresh ANonce and a higher replay counter, as an attacker sends it. */
extern int wireless_peer_forge_m1(struct wireless_peer*peer);
/* A group key handshake with a fresh GTK; group_done completes on the reply. */
extern int wireless_peer_group_rekey(struct wireless_peer*peer);
/* A four-way PTK rekey; rekey_done completes once a protected M4 arrives. */
extern int wireless_peer_ptk_rekey(struct wireless_peer*peer);
/* Resends M3 with a higher counter, as an AP does after losing M4. */
extern int wireless_peer_resend_m3(struct wireless_peer*peer);
#endif
