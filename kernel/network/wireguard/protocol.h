/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef AUX_WIREGUARD_PROTOCOL_H
#define AUX_WIREGUARD_PROTOCOL_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define WG_TAG_SIZE 16
#define WG_COUNTER_WORDS 128
#define WG_COUNTER_WINDOW ((WG_COUNTER_WORDS-1)*64)
#define WG_REKEY_MESSAGES (UINT64_C(1)<<60)
#define WG_REJECT_MESSAGES (UINT64_MAX-WG_COUNTER_WINDOW-1)
#define WG_MTU 1420
#define WG_WIRE_MAX (sizeof(struct wg_data)+WG_MTU+15+WG_TAG_SIZE)

enum wg_message_type{WG_INIT=1,WG_RESPONSE,WG_COOKIE,WG_DATA};

struct wg_init{
	uint32_t type,sender;
	uint8_t ephemeral[32],static_box[48],timestamp_box[28];
	uint8_t mac1[16],mac2[16];
};

struct wg_response{
	uint32_t type,sender,receiver;
	uint8_t ephemeral[32],empty_box[16];
	uint8_t mac1[16],mac2[16];
};

struct wg_cookie{
	uint32_t type,receiver;
	uint8_t nonce[24],box[32];
};

struct wg_data{
	uint32_t type,receiver;
	uint64_t counter;
	uint8_t box[];
};

struct wg_identity{
	uint8_t secret[32],public[32],peer[32],shared[32];
	uint8_t mac_in[32],mac_out[32],cookie_key[32];
};

struct wg_noise{
	uint8_t hash[32],chain[32];
};

struct wg_handshake{
	struct wg_noise noise;
	uint8_t ephemeral[32],mac1[16];
	uint32_t index;
};

struct wg_session{
	uint8_t tx[32],rx[32];
	uint64_t born,sent,highest,used[WG_COUNTER_WORDS];
	uint32_t local,remote;
	bool valid,initiator;
};

extern bool wg_identity_init(struct wg_identity*id,const uint8_t secret[32],const uint8_t peer[32]);
extern void wg_mac(uint8_t out[16],const uint8_t key[32],const void*data,size_t length);
extern void wg_aead_seal(uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32],
	uint64_t counter,const uint8_t*ad,size_t adlen);
extern bool wg_aead_open(uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32],
	uint64_t counter,const uint8_t*ad,size_t adlen);
extern bool wg_noise_initiate(const struct wg_identity*id,struct wg_init*msg,
	struct wg_noise*noise,const uint8_t ephemeral[32],const uint8_t timestamp[12]);
extern bool wg_noise_reply(const struct wg_identity*id,const struct wg_init*msg,
	struct wg_response*out,const uint8_t ephemeral[32],uint8_t timestamp[12],struct wg_session*session);
extern bool wg_noise_finish(const struct wg_identity*id,const struct wg_handshake*hs,
	const struct wg_response*msg,struct wg_session*session);
extern bool wg_replay_accept(struct wg_session*key,uint64_t counter);

#endif
