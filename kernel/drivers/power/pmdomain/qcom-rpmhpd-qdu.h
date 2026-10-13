#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMHPD_QDU_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMHPD_QDU_H

#include"qcom-rpmhpd-resources.h"

/* QDU1000/QRU1000 RPMH powerdomains */
static struct rpmhpd *qdu1000_rpmhpds[] = {
	[QDU1000_CX] = &cx,
	[QDU1000_EBI] = &ebi,
	[QDU1000_MSS] = &mss,
	[QDU1000_MX] = &mx,
};

static const struct rpmhpd_desc qdu1000_desc = {
	.rpmhpds = qdu1000_rpmhpds,
	.num_pds = ARRAY_SIZE(qdu1000_rpmhpds),
};

#endif
