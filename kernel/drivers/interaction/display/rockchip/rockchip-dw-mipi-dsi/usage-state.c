/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Shared Rockchip DSI ownership and format state. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include"rockchip-dsi.h"

uint32_t rockchip_dsi_write_mask(uint32_t mask,uint32_t value){
	return (mask<<16)|(value&mask);
}

int rockchip_dsi_tx_claim(rockchip_dw_dsi*dsi,bool platform){
	int r;
	if(!dsi)return EINVAL;
	if((r=mutex_lock(&dsi->usage_lock)))return r;
	if(dsi->rx_in_use)r=EBUSY;
	else if(platform&&dsi->platform_claimed)r=EALREADY;
	else if(dsi->tx_users==UINT_MAX)r=EOVERFLOW;
	else{
		dsi->tx_users++;
		if(platform)dsi->platform_claimed=true;
		r=0;
	}
	mutex_unlock(&dsi->usage_lock);
	return r;
}

void rockchip_dsi_tx_release(rockchip_dw_dsi*dsi,bool platform){
	if(!dsi)return;
	(void)mutex_lock_uninterruptible(&dsi->usage_lock);
	if(!platform||dsi->platform_claimed){
		if(dsi->tx_users)dsi->tx_users--;
		if(platform)dsi->platform_claimed=false;
	}
	mutex_unlock(&dsi->usage_lock);
}

int rockchip_dsi_rx_claim(rockchip_dw_dsi*dsi){
	int r;
	if(!dsi)return EINVAL;
	if((r=mutex_lock(&dsi->usage_lock)))return r;
	if(dsi->tx_users||dsi->rx_in_use)r=EBUSY;
	else{
		dsi->rx_in_use=true;
		r=0;
	}
	mutex_unlock(&dsi->usage_lock);
	return r;
}

void rockchip_dsi_rx_release(rockchip_dw_dsi*dsi){
	if(!dsi)return;
	(void)mutex_lock_uninterruptible(&dsi->usage_lock);
	if(!dsi->rx_powered)dsi->rx_in_use=false;
	mutex_unlock(&dsi->usage_lock);
}

unsigned rockchip_dsi_format_bpp(uint32_t format){
	switch(format){
	case MIPI_DSI_FMT_RGB888:
	case MIPI_DSI_FMT_RGB666:
		return 24;
	case MIPI_DSI_FMT_RGB666_PACKED:
		return 18;
	case MIPI_DSI_FMT_RGB565:
		return 16;
	default:
		return 0;
	}
}
