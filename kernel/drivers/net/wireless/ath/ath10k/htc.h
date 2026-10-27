/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_HTC_H
#define ATH10K_HTC_H
#include"ce.h"
#include"../common/htc.h"

enum ath10k_htc_state{ATH10K_HTC_WAIT,ATH10K_HTC_CONNECT,ATH10K_HTC_RESPONSE,ATH10K_HTC_SETUP,ATH10K_HTC_RUNNING};
struct ath10k_endpoint{
	uint16_t service,max_size,credits;
	uint8_t sequence,pipe;
	bool flow;
};
struct ath10k_htc{
	struct ath10k_ce*ce;
	struct ath_htc_ready ready;
	struct ath10k_endpoint endpoint[ATH_HTC_ENDPOINTS];
	void*priv;
	void(*receive)(void*priv,unsigned service,const void*data,size_t len);
	spinlock lock;
	uint64_t deadline;
	unsigned service_index;
	enum ath10k_htc_state state;
	int error;
};

extern void ath10k_htc_init(struct ath10k_htc*h,struct ath10k_ce*ce,uint64_t now);
extern void ath10k_htc_receive(struct ath10k_htc*h,const void*data,size_t len);
extern int ath10k_htc_poll(struct ath10k_htc*h,uint64_t now);
extern int ath10k_htc_send(struct ath10k_htc*h,unsigned service,const void*data,size_t len,unsigned id);
#endif
