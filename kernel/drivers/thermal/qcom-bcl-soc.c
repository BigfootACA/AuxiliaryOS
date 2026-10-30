/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/sensors/thermal.h>
#include<kernel/core/initdata.h>

static const thermal_unavailable_provider bcl_soc={
	.compatible="qcom,msm-bcl-soc",
	.reason="unavailable: remote provider not implemented",
};
INITDATA(bcl_soc,INITDATA_THERMAL_UNAVAILABLE,&bcl_soc);
