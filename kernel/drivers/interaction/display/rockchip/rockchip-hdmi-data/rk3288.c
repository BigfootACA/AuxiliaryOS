/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

const rockchip_hdmi_variant rk3288_hdmi={.name="RK3288",.max_clock_khz=340000,.lcdsel_reg=RK3288_GRF_SOC_CON6,.lcdsel_mask=RK3288_HDMI_LCDC_SEL};

REGISTER_ROCKCHIP_HDMI_VARIANT(rk3288_hdmi);
