/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm Embedded USB Debugger control interface
 */

#ifndef _KERNEL_QCOM_EUD_H
#define _KERNEL_QCOM_EUD_H

#include<stdbool.h>

typedef struct device device;

extern int qcom_eud_set_enabled(device*dev,bool enable);
extern bool qcom_eud_is_enabled(device*dev);

#endif
