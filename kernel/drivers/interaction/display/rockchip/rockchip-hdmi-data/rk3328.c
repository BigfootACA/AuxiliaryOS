/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

const rockchip_hdmi_variant rk3328_hdmi={.name="RK3328",.max_clock_khz=594000,.lcdsel_reg=-1,.prefer_external_phy=true};

REGISTER_ROCKCHIP_HDMI_VARIANT(rk3328_hdmi);
