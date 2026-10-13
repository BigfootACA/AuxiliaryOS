/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rockchip-vop.h"

uint32_t vop_field_read(rockchip_vop*vop,const rockchip_vop_reg*field){
	if(unlikely(!vop||!field||!field->mask))return 0;
	return (vop_read(vop,field->offset)>>field->shift)&field->mask;
}

void vop_field_write(rockchip_vop*vop,const rockchip_vop_reg*field,uint32_t value){
	uint32_t mask;
	if(unlikely(!vop||!field||!field->mask))return;
	mask=field->mask<<field->shift;
	value=(value&field->mask)<<field->shift;
	if(field->write_mask)vop_write(vop,field->offset,value|(mask<<16));
	else vop_update(vop,field->offset,mask,value);
}

void vop_cfg_done(rockchip_vop*vop){
	vop_field_write(vop,&vop->variant->cfg_done,1U);
}
