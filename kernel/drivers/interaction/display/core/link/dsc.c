/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/interaction/display/display.h>

static uint64_t dsc_div_round_up(uint64_t value,uint64_t divisor){
	return divisor?(value+divisor-1U)/divisor:UINT64_MAX;
}

int display_dsc_compute_rc_parameters(display_dsc_config*c){
	uint64_t groups_per_line,groups_total,num_extra_mux_bits,slice_bits;
	uint64_t final_scale,rbs_min,hrd_delay,value;
	bool invalid;
	invalid=!c||c->dsc_version_major!=1U||c->dsc_version_minor>2U||
		(c->bits_per_component!=8U&&c->bits_per_component!=10U&&c->bits_per_component!=12U)||
		!c->bits_per_pixel||!c->slice_width||!c->slice_height||!c->pic_width||!c->pic_height||!c->slice_count||
		!c->mux_word_size||!c->rc_model_size||c->initial_offset>=c->rc_model_size;
	if(unlikely(invalid))return EINVAL;
	if(c->native_420||c->native_422){
		groups_per_line=dsc_div_round_up(c->slice_width/2U,3U);
		value=(uint64_t)(c->slice_width/2U)*c->bits_per_pixel;
	}else{
		groups_per_line=dsc_div_round_up(c->slice_width,3U);
		value=(uint64_t)c->slice_width*c->bits_per_pixel;
	}
	value=dsc_div_round_up(value,8U*16U);
	if(!value||value>UINT16_MAX)return ERANGE;
	c->slice_chunk_size=(uint16_t)value;
	if(c->convert_rgb)
		num_extra_mux_bits=3U*(c->mux_word_size+4U*c->bits_per_component+4U-2U);
	else if(c->native_422)
		num_extra_mux_bits=4U*c->mux_word_size+4U*c->bits_per_component+4U+3U*4U*c->bits_per_component-2U;
	else num_extra_mux_bits=3U*c->mux_word_size+4U*c->bits_per_component+4U+2U*4U*c->bits_per_component-2U;
	slice_bits=8U*(uint64_t)c->slice_chunk_size*c->slice_height;
	if(slice_bits<=num_extra_mux_bits)return ERANGE;
	while(num_extra_mux_bits&&(slice_bits-num_extra_mux_bits)%c->mux_word_size)num_extra_mux_bits--;
	if(groups_per_line<(uint64_t)(c->initial_scale_value>8U?c->initial_scale_value-8U:0U))
		c->initial_scale_value=(uint8_t)MIN(groups_per_line+8U,UINT8_MAX);
	value=c->initial_scale_value>8U?groups_per_line/(c->initial_scale_value-8U):4095U;
	if(value>UINT16_MAX)return ERANGE;
	c->scale_decrement_interval=(uint16_t)value;
	value=c->rc_model_size-((uint64_t)c->initial_xmit_delay*c->bits_per_pixel+8U)/16U+num_extra_mux_bits;
	if(value>=c->rc_model_size||value>UINT16_MAX)return ERANGE;
	c->final_offset=(uint16_t)value;
	final_scale=(uint64_t)c->rc_model_size*8U/(c->rc_model_size-c->final_offset);
	value=c->slice_height>1U?dsc_div_round_up((uint64_t)c->first_line_bpg_offset<<11,c->slice_height-1U):0;
	if(value>UINT16_MAX)return ERANGE;
	c->nfl_bpg_offset=(uint16_t)value;
	groups_total=groups_per_line*c->slice_height;
	value=dsc_div_round_up(((uint64_t)c->rc_model_size-c->initial_offset+num_extra_mux_bits)<<11,groups_total);
	if(value>UINT16_MAX)return ERANGE;
	c->slice_bpg_offset=(uint16_t)value;
	if(final_scale>9U){
		value=(uint64_t)c->final_offset*(1U<<11)/
			((uint64_t)(c->nfl_bpg_offset+c->slice_bpg_offset)*(final_scale-9U));
		if(value>UINT16_MAX)return ERANGE;
		c->scale_increment_interval=(uint16_t)value;
	}else c->scale_increment_interval=0;
	rbs_min=(uint64_t)c->rc_model_size-c->initial_offset+
		dsc_div_round_up((uint64_t)c->initial_xmit_delay*c->bits_per_pixel,16U)+groups_per_line*c->first_line_bpg_offset;
	hrd_delay=dsc_div_round_up(rbs_min*16U,c->bits_per_pixel);
	if(hrd_delay<c->initial_xmit_delay||hrd_delay-c->initial_xmit_delay>UINT16_MAX)return ERANGE;
	c->initial_dec_delay=(uint16_t)(hrd_delay-c->initial_xmit_delay);
	value=hrd_delay*c->bits_per_pixel/16U;
	if(value>UINT16_MAX)return ERANGE;
	c->rc_bits=(uint16_t)value;
	return 0;
}

static void dsc_put_be16(uint8_t*out,uint16_t value){
	out[0]=(uint8_t)(value>>8),out[1]=(uint8_t)value;
}

int display_dsc_pack_pps(const display_dsc_config*c,uint8_t pps[128]){
	uint16_t range;
	if(unlikely(!c||!pps||!c->slice_chunk_size))return EINVAL;
	memzero(pps,128);
	pps[0]=(uint8_t)(c->dsc_version_minor|(c->dsc_version_major<<4));
	pps[3]=(uint8_t)(c->line_buf_depth|(c->bits_per_component<<4));
	pps[4]=(uint8_t)(((c->bits_per_pixel>>8)&3U)|
		((unsigned)c->vbr_enable<<2)|((unsigned)c->simple_422<<3)|
		((unsigned)c->convert_rgb<<4)|((unsigned)c->block_pred_enable<<5));
	pps[5]=(uint8_t)c->bits_per_pixel;
	dsc_put_be16(&pps[6],c->pic_height);
	dsc_put_be16(&pps[8],c->pic_width);
	dsc_put_be16(&pps[10],c->slice_height);
	dsc_put_be16(&pps[12],c->slice_width);
	dsc_put_be16(&pps[14],c->slice_chunk_size);
	pps[16]=(uint8_t)((c->initial_xmit_delay>>8)&3U);
	pps[17]=(uint8_t)c->initial_xmit_delay;
	dsc_put_be16(&pps[18],c->initial_dec_delay);
	pps[21]=c->initial_scale_value;
	dsc_put_be16(&pps[22],c->scale_increment_interval);
	pps[24]=(uint8_t)((c->scale_decrement_interval>>8)&0xfU);
	pps[25]=(uint8_t)c->scale_decrement_interval;
	pps[27]=c->first_line_bpg_offset;
	dsc_put_be16(&pps[28],c->nfl_bpg_offset);
	dsc_put_be16(&pps[30],c->slice_bpg_offset);
	dsc_put_be16(&pps[32],c->initial_offset);
	dsc_put_be16(&pps[34],c->final_offset);
	pps[36]=c->flatness_min_qp,pps[37]=c->flatness_max_qp;
	dsc_put_be16(&pps[38],c->rc_model_size);
	pps[40]=c->rc_edge_factor;
	pps[41]=c->rc_quant_incr_limit0,pps[42]=c->rc_quant_incr_limit1;
	pps[43]=(uint8_t)(c->rc_tgt_offset_low|(c->rc_tgt_offset_high<<4));
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES-1U;i++)pps[44U+i]=(uint8_t)c->rc_buf_thresh[i];
	for(unsigned i=0;i<DISPLAY_DSC_NUM_BUF_RANGES;i++){
		range=(uint16_t)(((uint16_t)c->rc_range_params[i].range_min_qp<<11)|
			((uint16_t)c->rc_range_params[i].range_max_qp<<6)|(c->rc_range_params[i].range_bpg_offset&0x3fU));
		dsc_put_be16(&pps[58U+i*2U],range);
	}
	pps[88]=(uint8_t)((unsigned)c->native_422|((unsigned)c->native_420<<1));
	pps[89]=c->second_line_bpg_offset;
	dsc_put_be16(&pps[90],c->nsl_bpg_offset);
	dsc_put_be16(&pps[92],c->second_line_offset_adj);
	return 0;
}
