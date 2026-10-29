/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

const rockchip_hdmi_variant rk3568_hdmi={.name="RK3568",.max_clock_khz=594000,.lcdsel_reg=-1,.rk3568_io=true};

REGISTER_ROCKCHIP_HDMI_VARIANT(rk3568_hdmi);
