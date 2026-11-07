/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SOC_QCOM_FIRMWARE_H
#define KERNEL_SOC_QCOM_FIRMWARE_H
#include<kernel/firmware/firmware.h>

extern int qcom_request_firmware_partitions(const firmware**out,const char*name,device*dev);

#endif
