/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_RPMHPD_BUS_H
#define QCOM_RPMHPD_BUS_H

#include<kernel/ipc/ipcbus.h>

#define RPMHPD_VOTE_HISTORY 16U

typedef struct rpmhpd_vote{
	uint64_t time_ms;
	unsigned requested_corner,active_corner;
	uint32_t requested_level,active_level;
	bool synced;
}rpmhpd_vote;

typedef struct rpmhpd_status{
	const char*name,*resource;
	unsigned requested_corner,active_corner;
	uint32_t requested_level,active_level;
	bool enabled,synced;
	unsigned count;
	rpmhpd_vote history[RPMHPD_VOTE_HISTORY];
}rpmhpd_status;

struct rpmhpd;
extern void qcom_rpmhpd_read_status(struct rpmhpd*pd,rpmhpd_status*status);
extern int qcom_rpmhpd_bus_register(device*dev,struct rpmhpd*pd);
extern void qcom_rpmhpd_bus_unregister(struct rpmhpd*pd);

#endif
