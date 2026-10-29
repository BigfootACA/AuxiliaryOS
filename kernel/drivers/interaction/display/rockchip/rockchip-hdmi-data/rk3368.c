/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

const rockchip_hdmi_variant rk3368_hdmi={.name="RK3368",.max_clock_khz=340000,.lcdsel_reg=-1};

REGISTER_ROCKCHIP_HDMI_VARIANT(rk3368_hdmi);
