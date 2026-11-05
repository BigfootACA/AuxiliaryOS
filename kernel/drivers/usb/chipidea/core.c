// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea controller reset, device mode and capability access. */

#define TAG "chipidea-core"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include"udc.h"

#define CI_CONTROLLER_RESET_POLL 1000U

static uint32_t ci_core_read(ci_hdrc*ci,size_t offset){
	return ci->read32(ci->io_context,ci->op+offset);
}

static uint32_t ci_core_cap_read(ci_hdrc*ci,size_t offset){
	return ci->read32(ci->io_context,ci->base+offset);
}

static int ci_core_write_op(ci_hdrc*ci,size_t offset,uint32_t value){
	if(unlikely(!ci||!ci->op||!ci->write32))RET(EINVAL);
	if(offset+sizeof(value)>ci->op_length)RET(ERANGE);
	ci->write32(ci->io_context,ci->op+offset,value);
	return 0;
}

int ci_core_hw_ep_count(ci_hdrc*ci,unsigned*count){
	uint32_t dccparams;
	unsigned endpoints;
	if(unlikely(!ci||!count||!ci->base||!ci->read32))RET(EINVAL);
	if(ci->base_length<CI_CAP_OFFSET+CI_CAP_DCCPARAMS+sizeof(uint32_t))RET(ERANGE);
	dccparams=ci_core_cap_read(ci,CI_CAP_OFFSET+CI_CAP_DCCPARAMS);
	if(!(dccparams&CI_DCCPARAMS_DC))RET(ENODEV);
	endpoints=dccparams&CI_DCCPARAMS_DEN;
	if(!endpoints||endpoints>CI_UDC_MAX_ENDPOINTS/2U)RET(EINVAL);
	*count=endpoints*2U;
	return 0;
}

int ci_core_controller_reset(ci_hdrc*ci){
	int r;
	if(unlikely(!ci||!ci->op||!ci->read32||!ci->write32))RET(EINVAL);
	if((r=ci_core_write_op(ci,CI_OP_ENDPTFLUSH,~0U)))return r;
	if((r=ci_core_write_op(ci,CI_OP_USBCMD,0)))return r;
	if((r=ci_core_write_op(ci,CI_OP_USBCMD,CI_USBCMD_RST)))return r;
	for(unsigned i=0;i<CI_CONTROLLER_RESET_POLL;i++){
		if(!(ci_core_read(ci,CI_OP_USBCMD)&CI_USBCMD_RST))
			return ci->reset_done?ci->reset_done(ci):0;
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

int ci_core_device_mode(ci_hdrc*ci){
	uint32_t mode;
	int r;
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	if((r=ci_core_controller_reset(ci)))return r;
	if((r=ci_core_write_op(ci,CI_OP_USBMODE,CI_USBMODE_CM_IDLE)))return r;
	if((r=ci_core_write_op(ci,CI_OP_USBMODE,CI_USBMODE_CM_DC)))return r;
	mode=ci_core_read(ci,CI_OP_USBMODE);
	if((r=ci_core_write_op(ci,CI_OP_USBMODE,mode|CI_USBMODE_SLOM)))return r;
	if((ci_core_read(ci,CI_OP_USBMODE)&CI_USBMODE_CM)!=CI_USBMODE_CM_DC)RET(ENODEV);
	if((r=ci_host_phy_set_mode(ci,PHY_MODE_USB_DEVICE)))return r;
	return 0;
}

int ci_core_host_mode(ci_hdrc*ci){
	int r=ci_core_controller_reset(ci);
	return r?:ci_core_host_config(ci);
}

int ci_core_host_config(ci_hdrc*ci){
	uint32_t mode;
	int r;
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	if((r=ci_core_write_op(ci,CI_OP_USBMODE,CI_USBMODE_CM_IDLE)))return r;
	if((r=ci_core_write_op(ci,CI_OP_USBMODE,CI_USBMODE_CM_HC)))return r;
	mode=ci_core_read(ci,CI_OP_USBMODE);
	if((mode&CI_USBMODE_CM)!=CI_USBMODE_CM_HC)RET(ENODEV);
	if((r=ci_host_phy_set_mode(ci,PHY_MODE_USB_HOST)))return r;
	return 0;
}

int ci_core_device_reset(ci_hdrc*ci){
	int r;
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	for(unsigned i=0;i<CI_CONTROLLER_RESET_POLL;i++){
		if(!(ci_core_read(ci,CI_OP_ENDPTPRIME)&0xffffffffU))break;
		if(i+1U==CI_CONTROLLER_RESET_POLL)RET(ETIMEDOUT);
		cpu_relax();
	}
	if((r=ci_core_write_op(ci,CI_OP_DEVICEADDR,0)))return r;
	if((r=ci_core_write_op(ci,CI_OP_ENDPTFLUSH,~0U)))return r;
	if((r=ci_core_write_op(ci,CI_OP_ENDPTSETUPSTAT,0)))return r;
	if((r=ci_core_write_op(ci,CI_OP_ENDPTCOMPLETE,~0U)))return r;
	return 0;
}
