/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H
#define KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H

#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/interconnect.h>

typedef struct qcom_dwc3_interconnect{
	icc_path*ddr;
	icc_path*apps;
}qcom_dwc3_interconnect;

extern int qcom_dwc3_interconnect_prepare(device*dev,qcom_dwc3_interconnect*interconnect);
extern void qcom_dwc3_interconnect_release(qcom_dwc3_interconnect*interconnect);
extern int qcom_dwc3_legacy_set_vbus_override(device*child,bool enabled);

#endif
