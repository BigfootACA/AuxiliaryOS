/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH10K_NATIVE_CORE_H
#define ATH10K_NATIVE_CORE_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/workqueue.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include"snoc.h"
#include"wmi.h"
#include"htt.h"

struct ath10k_core{
	device*dev;
	ath10k_snoc snoc;
	struct ath10k_ce ce;
	struct ath10k_htc htc;
	struct ath10k_wmi wmi;
	struct ath10k_htt htt;
	struct ieee80211_hw*hw;
	struct ieee80211_channel channels[CFG80211_MAX_CHANNELS];
	size_t n_channels;
	mutex io;
	uint32_t frequency,request,vdev_status;
	bool vdev_created,vdev_started,vdev_done,associated,pmf;
	bool scan_active,scan_cancelled;
	uint32_t scan_id;
	uint64_t scan_cookie,scan_deadline;
	work_struct scan_complete_work;
	uint64_t scan_complete_cookie;
	bool scan_complete_aborted,scan_complete_ready;
	void*base;
	size_t size;
	regulator*supplies[5];
	clk*clocks[2];
	bool supply_on[5],clock_on[2];
	uint32_t voltage_min[5],voltage_max[5],load[5],settle[5];
	bool voltage_set[5],load_set[5];
	unsigned irqs[12];
	unsigned n_irq;
	delayed_work work;
	workqueue*queue;
	bool stopping,initialized,powered,allocated,transport,reported,failed;
};

extern int ath10k_power_get(struct ath10k_core*ar);
extern int ath10k_power_on(struct ath10k_core*ar);
extern int ath10k_power_off(struct ath10k_core*ar);
extern int ath10k_power_put(struct ath10k_core*ar);
extern int ath10k_pump(struct ath10k_core*ar,uint64_t now);
extern int ath10k_radio_register(struct ath10k_core*ar);
extern int ath10k_radio_unregister(struct ath10k_core*ar);
extern void ath10k_scan_complete_locked(struct ath10k_core*ar,bool aborted);
#ifdef CONFIG_FULL_SELFTEST
extern int ath10k_test_stop(struct ath10k_core*ar);
#endif
extern void ath10k_radio_event(void*priv,unsigned id,const void*data,size_t len);
extern void ath10k_radio_poll(struct ath10k_core*ar,uint64_t now);
#endif
