/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm sleep-statistics removal and driver registration. */

#define TAG "qcom-stats"
#include"qcom-stats.h"

static int qcom_stats_remove(device*dev){
	qcom_stats*stats=dev?dev->data:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!stats))return EINVAL;
	flags=spinlock_lock_irqsave(&stats->lock);
	stats->removing=true;
	stats->ready=false;
	if(stats->users){
		stats->removing=false;
		stats->ready=true;
		spinlock_unlock_irqrestore(&stats->lock,flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&stats->lock,flags);
	if(stats->registered){
		r=devfs_unregister(stats->name,FILE_CHAR,makedev(QCOM_STATS_CHAR_MAJOR,stats->index));
		if(r&&r!=ENODEV){
			flags=spinlock_lock_irqsave(&stats->lock);
			stats->removing=false;
			stats->ready=true;
			spinlock_unlock_irqrestore(&stats->lock,flags);
			return r;
		}
		stats->registered=false;
	}
	qmp_put(stats->qmp_handle);
	stats->qmp_handle=NULL;
	if(stats->index_reserved){
		stats_release_index(stats->index);
		stats->index_reserved=false;
	}
	stats->removing=false;
	return 0;
}

static const of_match qcom_stats_matches[]={
	{"qcom,apq8084-rpm-stats",&rpm_dba0_config},
	{"qcom,msm8226-rpm-stats",&rpm_dba0_config},
	{"qcom,msm8916-rpm-stats",&rpm_dba0_config},
	{"qcom,msm8974-rpm-stats",&rpm_dba0_config},
	{"qcom,rpm-stats",&rpm_dynamic_config},
	{"qcom,rpmh-stats",&rpmh_config},
	{"qcom,sdm845-rpmh-stats",&rpmh_sdm845_config},
	{NULL,NULL},
};

static driver qcom_stats_driver={
	.id="qcom-stats",
	.name="Qualcomm RPM/RPMh sleep statistics",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_stats),
	.probe=qcom_stats_probe,
	.remove=qcom_stats_remove,
	.of=(of_match*)qcom_stats_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qcom_stats_driver);
