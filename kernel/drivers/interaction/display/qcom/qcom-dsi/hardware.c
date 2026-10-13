/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM DSI controller programming and power sequencing. */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<string.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/time/timer.h>

static clk*dsi_find_clock(qcom_dsi*d,const char*name){
	for(unsigned i=0;i<d->clock_count;i++)if(!strcmp(d->clock_names[i],name))return d->clocks[i];
	return NULL;
}

static int dsi_set_one_clock(qcom_dsi*d,const char*name,uint64_t rate){
	clk*clock=dsi_find_clock(d,name);
	int r;
	if(!clock)return 0;
	r=clk_set_rate(clock,rate);
	return r==ENOTSUP?0:r;
}

static int dsi_set_clock_rates(qcom_dsi*d){
	uint64_t byte_intf=d->phy_timing.byte_intf_clk_div_2?d->byte_rate/2U:d->byte_rate;
	uint64_t src_rate=d->pixel_rate*dsi_format_bpp(d->format)/8U;
	CHKRET(dsi_set_one_clock(d,"byte",d->byte_rate));
	CHKRET(dsi_set_one_clock(d,"byte_clk",d->byte_rate));
	CHKRET(dsi_set_one_clock(d,"byte_clk_rcg",d->byte_rate));
	CHKRET(dsi_set_one_clock(d,"byte_intf",byte_intf));
	CHKRET(dsi_set_one_clock(d,"byte_intf_clk",byte_intf));
	CHKRET(dsi_set_one_clock(d,"src_byte_clk",d->byte_rate));
	CHKRET(dsi_set_one_clock(d,"pixel",d->pixel_rate));
	CHKRET(dsi_set_one_clock(d,"pixel_clk",d->pixel_rate));
	CHKRET(dsi_set_one_clock(d,"pixel_clk_rcg",d->pixel_rate));
	CHKRET(dsi_set_one_clock(d,"src_pixel_clk",d->pixel_rate));
	CHKRET(dsi_set_one_clock(d,"src",src_rate));
	CHKRET(dsi_set_one_clock(d,"core",d->esc_rate));
	CHKRET(dsi_set_one_clock(d,"esc",d->esc_rate));
	CHKRET(dsi_set_one_clock(d,"esc_clk",d->esc_rate));
	return 0;
}

static int dsi_enable_clocks(qcom_dsi*d){
	int r;
	for(unsigned i=0;i<d->clock_count;i++){
		if((r=clk_prepare_enable(d->clocks[i]))!=0){
			while(d->clocks_enabled)clk_disable_unprepare(d->clocks[--d->clocks_enabled]);
			return r;
		}
		d->clocks_enabled++;
	}
	return 0;
}

static void dsi_disable_clocks(qcom_dsi*d){
	while(d->clocks_enabled)clk_disable_unprepare(d->clocks[--d->clocks_enabled]);
}

static int dsi_enable_supplies(qcom_dsi*d){
	int r;
	for(unsigned i=0;i<d->supply_count;i++){
		if((r=regulator_enable(d->supplies[i]))!=0){
			while(d->supplies_enabled)(void)regulator_disable(d->supplies[--d->supplies_enabled]);
			return r;
		}
		d->supplies_enabled++;
	}
	return 0;
}

static void dsi_disable_supplies(qcom_dsi*d){
	while(d->supplies_enabled)(void)regulator_disable(d->supplies[--d->supplies_enabled]);
}

static int dsi_enable_panel_supplies(qcom_dsi*d){
	int r;
	for(unsigned i=0;i<d->panel_supply_count;i++){
		qcom_dsi_supply_config*config=&d->panel_supply_configs[i];
		if(config->enable_load>=0){
			r=regulator_set_load(d->panel_supplies[i],config->enable_load);
			if(r&&r!=ENOTSUP)goto fail;
		}
		if((r=regulator_enable(d->panel_supplies[i]))!=0){
			if(config->disable_load>=0)
				(void)regulator_set_load(d->panel_supplies[i],config->disable_load);
			goto fail;
		}
		d->panel_supplies_enabled++;
		if(config->post_on_ms)msleep(config->post_on_ms);
	}
	return 0;
fail:
	while(d->panel_supplies_enabled){
		unsigned index=--d->panel_supplies_enabled;
		qcom_dsi_supply_config*config=&d->panel_supply_configs[index];
		(void)regulator_disable(d->panel_supplies[index]);
		if(config->disable_load>=0)
			(void)regulator_set_load(d->panel_supplies[index],config->disable_load);
	}
	return r;
}

static void dsi_disable_panel_supplies(qcom_dsi*d){
	while(d->panel_supplies_enabled){
		unsigned index=--d->panel_supplies_enabled;
		qcom_dsi_supply_config*config=&d->panel_supply_configs[index];
		(void)regulator_disable(d->panel_supplies[index]);
		if(config->disable_load>=0)
			(void)regulator_set_load(d->panel_supplies[index],config->disable_load);
	}
}

void dsi_soft_reset(qcom_dsi*d){
	uint32_t ctrl=dsi_read(d,DSI_CTRL);
	uint32_t clocks=dsi_read(d,DSI_CLK_CTRL);
	dsi_write(d,DSI_CTRL,ctrl&~(DSI_CTRL_ENABLE|DSI_CTRL_VIDEO_MODE|DSI_CTRL_COMMAND_MODE));
	mem_barrier();
	dsi_write(d,DSI_CLK_CTRL,clocks|DSI_CLK_DYNAMIC_FORCE_ON);
	mem_barrier();
	dsi_write(d,DSI_RESET,1);
	mem_barrier();
	msleep(DSI_RESET_TOGGLE_DELAY_MS);
	dsi_write(d,DSI_RESET,0);
	mem_barrier();
	dsi_write(d,DSI_CLK_CTRL,clocks);
	mem_barrier();
	dsi_write(d,DSI_CTRL,ctrl);
	mem_barrier();
}

static void dsi_program_compression(qcom_dsi*d){
	uint32_t bytes_per_packet;
	uint32_t total_bytes;
	uint32_t packets;
	uint32_t eol;
	uint32_t value;
	if(!d->dsc){
		dsi_write(d,DSI_VIDEO_COMPRESSION_CTRL,0);
		dsi_write(d,DSI_COMMAND_COMPRESSION_CTRL,0);
		return;
	}
	bytes_per_packet=d->dsc->slice_chunk_size*(d->downstream_slices_per_packet?:1U);
	total_bytes=d->dsc->slice_chunk_size*d->dsc->slice_count;
	packets=d->dsc->slice_count/(d->downstream_slices_per_packet?:1U);
	eol=total_bytes%3U;
	value=DSI_COMPRESSION_ENABLE|DSI_COMPRESSION_EOL(eol)|DSI_COMPRESSION_PKTS(packets>>1U);
	if(d->mode_flags&MIPI_DSI_MODE_VIDEO){
		value|=DSI_COMPRESSION_DATATYPE(MIPI_DSI_COMPRESSED_PIXEL_STREAM)|DSI_COMPRESSION_WORD_COUNT(bytes_per_packet);
		dsi_write(d,DSI_VIDEO_COMPRESSION_CTRL,value);
		dsi_write(d,DSI_COMMAND_COMPRESSION_CTRL,0);
	}else{
		value|=DSI_COMPRESSION_DATATYPE(MIPI_DSI_DCS_LONG_WRITE);
		dsi_write(d,DSI_COMMAND_COMPRESSION_CTRL,value);
		dsi_write(d,DSI_COMMAND_COMPRESSION_CTRL2,d->dsc->slice_chunk_size);
		dsi_write(d,DSI_VIDEO_COMPRESSION_CTRL,0);
	}
}

static void dsi_program_timing(qcom_dsi*d,const display_timing*m){
	uint32_t divider=d->bonded?2U:1U;
	uint32_t htotal=m->htotal/divider;
	uint32_t hdisplay=m->hdisplay/divider;
	uint32_t hs_end=(m->hsync_end-m->hsync_start)/divider;
	uint32_t vs_end=m->vsync_end-m->vsync_start;
	uint32_t ha_start=(m->htotal-m->hsync_start)/divider;
	uint32_t ha_end=ha_start+hdisplay;
	uint32_t va_start=m->vtotal-m->vsync_start;
	uint32_t va_end=va_start+m->vdisplay;
	if(d->dsc){
		uint32_t bits_per_clock=(d->mode_flags&MIPI_DSI_MODE_VIDEO)?d->dsc->bits_per_component*3U:(d->downstream?24U:48U);
		uint32_t bytes=d->dsc->slice_chunk_size*d->dsc->slice_count;
		htotal-=hdisplay;
		hdisplay=(bytes*8U+bits_per_clock-1U)/bits_per_clock;
		htotal+=hdisplay;
		ha_end=ha_start+hdisplay;
	}
	dsi_program_compression(d);
	dsi_write(d,DSI_HS_TIMER_CTRL,DSI_HS_TIMER_DEFAULT);
	if(d->mode_flags&MIPI_DSI_MODE_VIDEO){
		dsi_write(d,DSI_ACTIVE_H,(ha_end<<16)|ha_start);
		dsi_write(d,DSI_ACTIVE_V,(va_end<<16)|va_start);
		dsi_write(d,DSI_TOTAL,((m->vtotal-1U)<<16)|(htotal-1U));
		dsi_write(d,DSI_ACTIVE_HSYNC,hs_end<<16);
		dsi_write(d,DSI_ACTIVE_VSYNC_HPOS,0);
		dsi_write(d,DSI_ACTIVE_VSYNC_VPOS,vs_end<<16);
	}else{
		uint32_t slices_per_packet=d->downstream_slices_per_packet?:1U;
		uint32_t word_count=d->dsc?d->dsc->slice_chunk_size*slices_per_packet+1U:hdisplay*dsi_format_bpp(d->format)/8U+1U;
		uint32_t stream_ctrl=(word_count<<16)|(d->channel<<8)|MIPI_DSI_DCS_LONG_WRITE;
		uint32_t stream_total=(m->vdisplay<<16)|hdisplay;
		dsi_write(d,DSI_CMD_MDP_STREAM0_CTRL,stream_ctrl);
		dsi_write(d,DSI_CMD_MDP_STREAM1_CTRL,stream_ctrl);
		dsi_write(d,DSI_CMD_MDP_STREAM0_TOTAL,stream_total);
		dsi_write(d,DSI_CMD_MDP_STREAM1_TOTAL,stream_total);
	}
}

static void dsi_program_controller(qcom_dsi*d,const display_timing*m){
	bool force_clock_lane_hs;
	uint32_t value;
	uint32_t traffic;
	dsi_soft_reset(d);
	dsi_program_timing(d,m);
	if(d->mode_flags&MIPI_DSI_MODE_VIDEO){
		traffic=(d->mode_flags&MIPI_DSI_MODE_VIDEO_BURST)?2U:(d->mode_flags&MIPI_DSI_MODE_VIDEO_SYNC_PULSE)?0U:1U;
		value=(d->channel&3U)|(dsi_video_format(d->format)<<4)|(traffic<<8)|BIT(12)|BIT(15);
		if(d->mode_flags&MIPI_DSI_MODE_VIDEO_HSE)value|=DSI_VID_PULSE_MODE_HSA_HE;
		if(d->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HFP)value|=DSI_VID_HFP_POWER_STOP;
		if(d->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HBP)value|=DSI_VID_HBP_POWER_STOP;
		if(d->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HSA)value|=DSI_VID_HSA_POWER_STOP;
		dsi_write(d,DSI_VID_CFG0,value);
		dsi_write(d,DSI_VID_CFG1,0);
	}else{
		dsi_write(d,DSI_CMD_CFG0,dsi_command_format(d->format));
		value=d->downstream?((uint32_t)d->downstream_wr_mem_continue<<8)|d->downstream_wr_mem_start:0x3c2cU;
		if(!d->downstream||d->downstream_insert_dcs_command)value|=BIT(16);
		dsi_write(d,DSI_CMD_CFG1,value);
		if(d->is_6g&&d->hw_version>=DSI_6G_VERSION_1_3)
			dsi_write(d,DSI_CMD_MODE_MDP_CTRL2,dsi_read(d,DSI_CMD_MODE_MDP_CTRL2)|BIT(16));
	}
	value=dsi_read(d,DSI_CMD_DMA_CTRL);
	value&=~(BIT(31)|BIT(30)|BIT(24)|BIT(29));
	value|=DSI_CMD_DMA_FROM_FRAMEBUFFER|DSI_CMD_DMA_LOW_POWER;
	dsi_write(d,DSI_CMD_DMA_CTRL,value);
	dsi_write(d,DSI_DMA_FIFO_CTRL,DSI_DMA_FIFO_READ_WATERMARK_15_16);
	value=DSI_TRIG_TE|(d->dma_trigger&7U)|(DSI_TRIG_MDP_NONE<<4)|(d->channel<<8);
	if(!d->downstream&&d->is_6g&&d->hw_version>=DSI_6G_VERSION_1_2)value|=DSI_TRIG_BLOCK_DMA_IN_FRAME;
	dsi_write(d,DSI_TRIG_CTRL,value);
	dsi_write(d,DSI_CLKOUT_TIMING_CTRL,((uint32_t)d->phy_timing.clk_post<<8)|d->phy_timing.clk_pre);
	if(d->is_6g&&d->hw_version>0x10000000U&&d->phy_timing.clk_pre_inc_by_2)dsi_write(d,DSI_T_CLK_PRE_EXTEND,1);
	if(d->downstream){
		value=dsi_property_present(&d->downstream_panel,"qcom,mdss-dsi-tx-eot-append")?1:0;
		if(dsi_property_present(&d->downstream_panel,"qcom,mdss-dsi-rx-eot-ignore"))value|=BIT(4);
	}else value=(d->mode_flags&MIPI_DSI_MODE_NO_EOT_PACKET)?0:1;
	dsi_write(d,DSI_EOT_PACKET_CTRL,value);
	dsi_write(d,DSI_ERR_INT_MASK0,0x13ff3fe0U);
	value=dsi_read(d,DSI_INTR_CTRL)|DSI_IRQ_MASK_ERROR;
	dsi_write(d,DSI_INTR_CTRL,value);
	dsi_write(d,DSI_CLK_CTRL,DSI_CLK_ENABLE_ALL);
	value=DSI_CTRL_CLOCK_LANE|DSI_CTRL_ENABLE|DSI_CTRL_ECC_CHECK|DSI_CTRL_CRC_CHECK;
	value|=(DSI_CTRL_LANE0<<d->lanes)-DSI_CTRL_LANE0;
	if(!(d->mode_flags&MIPI_DSI_MODE_VIDEO))value|=DSI_CTRL_COMMAND_MODE;
	dsi_write(d,DSI_LANE_SWAP_CTRL,d->lane_swap);
	if(d->downstream)
		force_clock_lane_hs=dsi_property_present(&d->downstream_panel,"qcom,mdss-dsi-force-clock-lane-hs");
	else force_clock_lane_hs=!(d->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS);
	if(force_clock_lane_hs)
		dsi_write(d,DSI_LANE_CTRL,(dsi_read(d,DSI_LANE_CTRL)&~DSI_LANE_HS_REQ_SEL_PHY)|DSI_LANE_FORCE_HS);
	else dsi_write(d,DSI_LANE_CTRL,0);
	dsi_write(d,DSI_CTRL,value);
	if(d->cphy&&d->length>=DSI_CPHY_MODE_CTRL+sizeof(uint32_t))dsi_write(d,DSI_CPHY_MODE_CTRL,1);
}

void dsi_reprogram_controller(qcom_dsi*d){
	if(unlikely(!d))return;
	dsi_program_controller(d,&d->timing);
}

int dsi_power_on(qcom_dsi*d,const display_timing*mode){
	qcom_dsi_phy_config config;
	int r;
	if(d->powered)return 0;
	CHKRET(dsi_calculate_rates(d,mode));
	if((r=dsi_enable_supplies(d))!=0)return r;
	if((r=dsi_enable_panel_supplies(d))!=0)goto fail_supplies;
	if(d->downstream&&(r=dsi_downstream_panel_quiesce(d))!=0)goto fail_panel_supplies;
	if((r=phy_init(d->dsi_phy))!=0)goto fail_panel_supplies;
	d->phy_initialized=true;
	if((r=phy_set_mode(d->dsi_phy,PHY_MODE_MIPI_DPHY,0))!=0)goto fail_phy;
	config=(qcom_dsi_phy_config){
		.bit_rate=d->bit_rate,
		.pixel_rate=d->pixel_rate,
		.esc_rate=d->esc_rate,
		.lanes=d->lanes,
		.cphy=d->cphy,
		.continuous_clock=!(d->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS),
		.timing=&d->phy_timing,
	};
	if((r=phy_configure(d->dsi_phy,&config))!=0)goto fail_phy;
	if((r=dsi_set_clock_rates(d))!=0)goto fail_phy;
	if((r=dsi_enable_clocks(d))!=0)goto fail_phy;
	if((r=phy_power_on(d->dsi_phy))!=0)goto fail_clocks;
	d->phy_powered=true;
	d->timing=*mode;
	dsi_reprogram_controller(d);
	d->powered=true;
	return 0;
fail_clocks:
	dsi_disable_clocks(d);
fail_phy:
	phy_exit(d->dsi_phy);
	d->phy_initialized=false;
fail_panel_supplies:
	dsi_disable_panel_supplies(d);
fail_supplies:
	dsi_disable_supplies(d);
	return r;
}

void dsi_power_off(qcom_dsi*d){
	if(!d||!d->powered)return;
	dsi_write(d,DSI_CTRL,0);
	dsi_write(d,DSI_CLK_CTRL,0);
	if(d->phy_powered){
		phy_power_off(d->dsi_phy);
		d->phy_powered=false;
	}
	dsi_disable_clocks(d);
	if(d->phy_initialized){
		phy_exit(d->dsi_phy);
		d->phy_initialized=false;
	}
	dsi_disable_panel_supplies(d);
	dsi_disable_supplies(d);
	d->powered=false;
	d->streaming=false;
}
