/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NET_MAC80211_HWSIM_H
#define _KERNEL_NET_MAC80211_HWSIM_H
#include<kernel/net/mac80211.h>

struct hwsim_radio;
typedef void(*hwsim_receive_fn)(void*priv,struct sk_buff*skb);
extern struct ieee80211_hw*mac80211_hwsim_create(const uint8_t addr[6]);
extern void mac80211_hwsim_destroy(struct ieee80211_hw*hw);
/* A raw radio endpoint for protocol peers; receive consumes the frame. */
extern struct hwsim_radio*mac80211_hwsim_peer(uint32_t freq,hwsim_receive_fn receive,void*priv);
extern void mac80211_hwsim_peer_destroy(struct hwsim_radio*radio);
extern int mac80211_hwsim_xmit(struct hwsim_radio*radio,struct sk_buff*skb);
#endif
