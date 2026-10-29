/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../dwc3-qcom.h"
#include<kernel/core/initdata.h>

static const qcom_dwc3_power_events qcom_dwc3_power_events_vendor={
	.layout=QCOM_DWC3_LAYOUT_VENDOR,
	.count=QCOM_DWC3_MAX_PORTS,
	.offsets={0x58U,0x1dcU,0x228U,0x238U},
};

INITDATA(qcom_dwc3_power_events_vendor,INITDATA_QCOM_DWC3_POWER_EVENTS,
	&qcom_dwc3_power_events_vendor);
