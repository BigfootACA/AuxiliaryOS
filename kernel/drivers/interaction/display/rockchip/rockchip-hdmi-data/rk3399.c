/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

const rockchip_hdmi_variant rk3399_hdmi={.name="RK3399",.max_clock_khz=594000,.lcdsel_reg=RK3399_GRF_SOC_CON20,.lcdsel_mask=RK3399_HDMI_LCDC_SEL};

REGISTER_ROCKCHIP_HDMI_VARIANT(rk3399_hdmi);
