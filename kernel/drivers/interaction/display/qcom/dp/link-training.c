/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

const uint32_t qcom_dp_standard_rates[DP_STANDARD_RATE_COUNT]={
	162000U,270000U,540000U,810000U,
};

int qcom_dp_dpcd_write_byte(qcom_dp*dp,uint32_t address,uint8_t value){
	int r=display_dp_dpcd_write(&dp->aux,address,&value,1);
	return r<0?-r:r;
}

bool qcom_dp_sink_rate_supported(const qcom_dp*dp,uint32_t rate){
	if(rate>dp->sink.max_rate_khz||rate>dp->source_max_rate_khz)return false;
	if(!dp->sink.use_rate_table)return true;
	for(unsigned i=0;i<dp->sink.supported_rate_count;i++)
		if(dp->sink.supported_rates_khz[i]==rate)return true;
	return false;
}

bool qcom_dp_mode_fits(uint32_t clock_khz,uint32_t rate_khz,unsigned lanes){
	uint64_t required=(uint64_t)clock_khz*24U;
	uint64_t available=(uint64_t)rate_khz*lanes*8U;
	return required<=available;
}

int qcom_dp_mode_valid(qcom_dp*dp,const display_timing*mode){
	static const unsigned lanes[]={1U,2U,4U};
	const uint32_t*rates=qcom_dp_standard_rates;
	size_t rate_count=DP_STANDARD_RATE_COUNT;
	bool invalid;
	if(!dp||!mode)return EINVAL;
	invalid=!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||mode->hdisplay>mode->hsync_start;
	invalid|=mode->hsync_start>mode->hsync_end||mode->hsync_end>mode->htotal||mode->vdisplay>mode->vsync_start;
	invalid|=mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal;
	if(unlikely(invalid))return EINVAL;
	if(dp->link_probed&&dp->sink.use_rate_table){
		rates=dp->sink.supported_rates_khz;
		rate_count=dp->sink.supported_rate_count;
	}
	for(size_t l=0;l<ARRAY_SIZE(lanes);l++)for(size_t r=0;r<rate_count;r++){
		if(lanes[l]>dp->source_lanes||(dp->link_probed&&lanes[l]>dp->sink.max_lanes))continue;
		if(dp->link_probed){
			if(!qcom_dp_sink_rate_supported(dp,rates[r]))continue;
		}else if(rates[r]>dp->source_max_rate_khz)continue;
		if(qcom_dp_mode_fits(mode->clock_khz,rates[r],lanes[l]))return 0;
	}
	return ERANGE;
}

static uint32_t dp_training_delay_us(const qcom_dp*dp,bool clock_recovery){
	unsigned interval=dp->sink.training_interval;
	if(clock_recovery&&dp->sink.revision>=0x14U)return 100U;
	if(!interval)return clock_recovery?100U:400U;
	if(interval>4U)interval=4U;
	return interval*4000U;
}

static bool dp_clock_recovery_ok(const uint8_t status[6],unsigned lanes){
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t nibble=(status[lane/2U]>>((lane&1U)*4U))&0x0fU;
		if(!(nibble&DP_LANE_CR_DONE))return false;
	}
	return true;
}

static bool dp_channel_eq_ok(const uint8_t status[6],unsigned lanes){
	if(!(status[2]&DP_INTERLANE_ALIGN_DONE))return false;
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t nibble=(status[lane/2U]>>((lane&1U)*4U))&0x0fU;
		uint8_t required=DP_LANE_CR_DONE|DP_LANE_CHANNEL_EQ_DONE|DP_LANE_SYMBOL_LOCKED;
		if((nibble&required)!=required)return false;
	}
	return true;
}

static void dp_adjust_levels(const uint8_t status[6],unsigned lanes,unsigned voltage[4],unsigned pre[4]){
	for(unsigned lane=0;lane<lanes;lane++){
		uint8_t request=(status[4U+lane/2U]>>((lane&1U)*4U))&0x0fU;
		voltage[lane]=MIN((unsigned)(request&0x3U),3U);
		pre[lane]=MIN((unsigned)((request>>2)&0x3U),3U-voltage[lane]);
	}
}

static int dp_program_levels(qcom_dp*dp,unsigned voltage[4],unsigned pre[4]){
	phy_configure_opts_dp options={
		.link_rate=dp->selected_rate_khz/100U,
		.lanes=dp->selected_lanes,
		.ssc=dp->sink.downspread_supported,
		.set_voltages=true,
	};
	uint8_t lane_set[4];
	int r;
	for(unsigned lane=0;lane<dp->selected_lanes;lane++){
		options.voltage[lane]=voltage[lane];
		options.pre[lane]=pre[lane];
		lane_set[lane]=(uint8_t)(voltage[lane]|pre[lane]<<DP_TRAIN_PRE_SHIFT);
		if(voltage[lane]>=3U)lane_set[lane]|=DP_TRAIN_MAX_SWING;
		if(pre[lane]>=3U-voltage[lane])lane_set[lane]|=DP_TRAIN_MAX_PRE;
	}
	if((r=phy_configure(dp->dp_phy,&options))!=0)return r;
	r=display_dp_dpcd_write(&dp->aux,DP_DPCD_TRAINING_LANE0_SET,lane_set,dp->selected_lanes);
	return r<0?-r:r;
}

static int dp_set_source_pattern(qcom_dp*dp,uint8_t pattern){
	uint32_t state;
	uint32_t status = 0;
	switch(pattern){
		case DP_TRAIN_PATTERN_DISABLE:
			state=0;
			break;
		case DP_TRAIN_PATTERN_1:
			state=DP_STATE_TPS1;
			break;
		case DP_TRAIN_PATTERN_2:
			state=DP_STATE_TPS2;
			break;
		case DP_TRAIN_PATTERN_3:
			state=DP_STATE_TPS3;
			break;
		case DP_TRAIN_PATTERN_4:
			state=DP_STATE_TPS4;
			break;
		default:
			return EINVAL;
	}
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,state);
	if(!state)return 0;
	uint32_t ready=state<<DP_MAINLINK_READY_TRAIN_SHIFT;
	for(unsigned timeout=10000;timeout;timeout--){
		status = qcom_dp_link_read(dp, REG_DP_MAINLINK_READY);
		if (status & ready)
			return 0;
		usleep(1);
	}
	if (dp->diagnostics)
		dev_info(dp->dev, "DP source pattern %u timeout: ready %#x, expected %#x",
			 pattern, status, ready);
	return ETIMEDOUT;
}

static int dp_set_training_pattern(qcom_dp*dp,uint8_t pattern){
	uint8_t sink=pattern;
	int r;
	if(pattern&&pattern!=DP_TRAIN_PATTERN_4)sink|=DP_LINK_SCRAMBLING_DISABLE;
	if((r=dp_set_source_pattern(dp,pattern))!=0)return r;
	return qcom_dp_dpcd_write_byte(dp,DP_DPCD_TRAINING_PATTERN_SET,sink);
}

static int dp_read_link_status(qcom_dp*dp,uint8_t status[6]){
	int r=display_dp_dpcd_read(&dp->aux,DP_DPCD_LANE_STATUS,status,6);
	return r<0?-r:r;
}

static int dp_train_clock_recovery(qcom_dp*dp){
	unsigned voltage[4]={0};
	unsigned pre[4]={0};
	unsigned last_voltage[4]={UINT_MAX,UINT_MAX,UINT_MAX,UINT_MAX};
	uint8_t status[6];
	int r;
	if((r=dp_set_training_pattern(dp,DP_TRAIN_PATTERN_1))!=0)return r;
	if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<10U;attempt++){
		bool unchanged=true;
		bool maximum=true;
		usleep(dp_training_delay_us(dp,true));
		if((r=dp_read_link_status(dp,status))!=0)return r;
		if(dp_clock_recovery_ok(status,dp->selected_lanes))return 0;
		dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
		for(unsigned lane=0;lane<dp->selected_lanes;lane++){
			if(voltage[lane]!=last_voltage[lane])unchanged=false;
			if(voltage[lane]<3U)maximum=false;
			last_voltage[lane]=voltage[lane];
		}
		if(unchanged&&maximum)return EIO;
		if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	}
	return ETIMEDOUT;
}

static int dp_train_channel_eq(qcom_dp*dp){
	unsigned voltage[4]={0};
	unsigned pre[4]={0};
	uint8_t status[6];
	uint8_t pattern=dp->sink.tps4_supported?DP_TRAIN_PATTERN_4:dp->sink.tps3_supported?DP_TRAIN_PATTERN_3:DP_TRAIN_PATTERN_2;
	int r;
	if((r=dp_read_link_status(dp,status))!=0)return r;
	dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
	if((r=dp_set_training_pattern(dp,pattern))!=0)return r;
	if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	for(unsigned attempt=0;attempt<8U;attempt++){
		usleep(dp_training_delay_us(dp,false));
		if((r=dp_read_link_status(dp,status))!=0)return r;
		if(!dp_clock_recovery_ok(status,dp->selected_lanes))return EAGAIN;
		if(dp_channel_eq_ok(status,dp->selected_lanes))return 0;
		dp_adjust_levels(status,dp->selected_lanes,voltage,pre);
		if((r=dp_program_levels(dp,voltage,pre))!=0)return r;
	}
	return ETIMEDOUT;
}

static int dp_train_link(qcom_dp*dp){
	int r=dp_train_clock_recovery(dp);
	int clear;
	const char *stage = "clock recovery";

	if (!r) {
		stage = "channel equalization";
		r = dp_train_channel_eq(dp);
	}
	if (r && dp->diagnostics)
		dev_info(dp->dev, "DP training %s failed: %s", stage, strerror(r));
	clear=dp_set_training_pattern(dp,DP_TRAIN_PATTERN_DISABLE);
	if (clear && dp->diagnostics)
		dev_info(dp->dev, "DP training pattern cleanup failed: %s", strerror(clear));
	return r?:clear;
}

static int dp_reset_training_controller(qcom_dp *dp)
{
	uint32_t phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK);
	uint32_t reset;

	if ((dp->clock_phases & phases) != phases)
		return EAGAIN;
	if (!dp->ahb.base || dp->ahb.length < REG_DP_SW_RESET + sizeof(uint32_t))
		return ERANGE;
	/* MAINLINK_CTRL reset alone cannot retire the previous PUSH_IDLE state. */
	reset = qcom_dp_ahb_read(dp, REG_DP_SW_RESET);
	qcom_dp_ahb_write(dp, REG_DP_SW_RESET, reset | DP_SW_RESET);
	usleep(1000);
	qcom_dp_ahb_write(dp, REG_DP_SW_RESET, reset & ~DP_SW_RESET);
	return 0;
}

static int dp_training_error(qcom_dp *dp, const char *stage, int error)
{
	if (error && dp->diagnostics)
		dev_info(dp->dev, "DP training stage %s failed: %s, clocks %#x, PHY %u/%u",
			 stage, strerror(error), dp->clock_phases,
			 dp->phy_initialized, dp->phy_powered);
	return error;
}

static int dp_set_controller_clocks(qcom_dp*dp,uint32_t rate_khz){
	int r;
	if(dp->link_clock&&(r=clk_set_rate(dp->link_clock,(uint64_t)rate_khz*1000U))!=0)return r;
	if(dp->link_iface_clock&&(r=clk_set_rate(dp->link_iface_clock,(uint64_t)rate_khz*250U))!=0)return r;
	return 0;
}

void qcom_dp_mainlink_enable(qcom_dp *dp)
{
	uint32_t value=qcom_dp_link_read(dp,REG_DP_MAINLINK_CTRL);
	uint32_t levels = qcom_dp_link_read(dp, REG_DP_MAINLINK_LEVELS);
	uint32_t safe_to_exit = 14;

	if (dp->selected_lanes == 2)
		safe_to_exit = 8;
	else if (dp->selected_lanes == 4)
		safe_to_exit = 5;
	qcom_dp_link_write(dp, REG_DP_MAINLINK_LEVELS, (levels & 0xfe0) | safe_to_exit);
	if (dp->mst_only)
		value |= DP_MAINLINK_MST;
	else
		value &= ~DP_MAINLINK_MST;
	value&=~(DP_MAINLINK_RESET|DP_MAINLINK_ENABLE);
	qcom_dp_link_write(dp,REG_DP_MAINLINK_CTRL,value);
	qcom_dp_link_write(dp,REG_DP_MAINLINK_CTRL,value|DP_MAINLINK_RESET);
	qcom_dp_link_write(dp,REG_DP_MAINLINK_CTRL,value);
	qcom_dp_link_write(dp,REG_DP_MAINLINK_CTRL,value|DP_MAINLINK_ENABLE|DP_MAINLINK_FB_BOUNDARY);
}

int qcom_dp_mainlink_disable(qcom_dp *dp)
{
	int r;

	if (!dp)
		return EINVAL;
	r = qcom_dp_tpg_stop(dp);
	if (r)
		return r;
	if (dp->clock_phases & BIT(QCOM_DP_CLOCK_LINK)) {
		uint32_t control = qcom_dp_link_read(dp, REG_DP_MAINLINK_CTRL);

		qcom_dp_link_write(dp, REG_DP_MAINLINK_CTRL, control & ~DP_MAINLINK_ENABLE);
		qcom_dp_mst_stream_config(dp, false);
	}
	r = qcom_dp_disable_clocks(dp, QCOM_DP_CLOCK_STREAM0);
	if (r)
		return r;
	r = qcom_dp_disable_clocks(dp, QCOM_DP_CLOCK_LINK);
	if (r)
		return r;
	dp->trained = false;
	dp->sink.configured = false;
	return 0;
}

static int dp_sink_link_config(qcom_dp*dp){
	uint8_t values[2];
	uint8_t spread=dp->sink.downspread_supported?DP_SPREAD_AMP_0_5:0;
	int r;
	if(dp->sink.use_rate_table){
		unsigned index;
		for(index=0;index<dp->sink.supported_rate_count;index++)
			if(dp->sink.supported_rates_khz[index]==dp->selected_rate_khz)break;
		if(index==dp->sink.supported_rate_count)return ENOTSUP;
		values[0]=0;
		dp->sink.current_rate_index=index;
		if((r=qcom_dp_dpcd_write_byte(dp,DP_DPCD_LINK_RATE_SET,(uint8_t)index))!=0)return r;
	}else values[0]=(uint8_t)(dp->selected_rate_khz/27000U);
	values[1]=(uint8_t)dp->selected_lanes;
	if(dp->sink.enhanced_framing)values[1]|=DP_LANE_COUNT_ENHANCED;
	r=display_dp_dpcd_write(&dp->aux,DP_DPCD_LINK_BW_SET,values,sizeof(values));
	if(r<0)return -r;
	if(r)return r;
	if((r=qcom_dp_dpcd_write_byte(dp,DP_DPCD_DOWNSPREAD_CTRL,spread))!=0)return r;
	if((r=qcom_dp_dpcd_write_byte(dp,DP_DPCD_CODING_SET,DP_SET_ANSI_8B10B))!=0)return r;
	if(dp->dpcd[DP_DPCD_EDP_CONFIGURATION_CAP]&DP_ALTERNATE_SCRAMBLER_RESET_CAP)
		return qcom_dp_dpcd_write_byte(dp,DP_DPCD_EDP_CONFIGURATION_SET,DP_ALTERNATE_SCRAMBLER_RESET_ENABLE);
	return 0;
}

uint32_t qcom_dp_link_configuration(const qcom_dp *dp)
{
	uint32_t config = DP_CONFIG_SYNC_CLK | DP_CONFIG_STATIC_MN | DP_CONFIG_PROGRESSIVE |
			  (2U << DP_CONFIG_LSCLK_SHIFT) | (1U << DP_CONFIG_BPC_SHIFT) |
			  ((dp->selected_lanes - 1U) << DP_CONFIG_LANES_SHIFT);

	if (dp->sink.enhanced_framing)
		config |= DP_CONFIG_ENHANCED;
	return config;
}

void qcom_dp_source_link_config(qcom_dp*dp){
	uint32_t config = qcom_dp_link_configuration(dp);
	uint32_t mapping=0;
	for(unsigned lane=0;lane<4U;lane++)mapping|=(uint32_t)(dp->lane_map[lane]&3U)<<(lane*2U);
	qcom_dp_link_write(dp,REG_DP_CONFIGURATION_CTRL,config);
	qcom_dp_link_write(dp,REG_DP_LOGICAL2PHYSICAL_LANE_MAPPING,mapping);
	qcom_dp_link_write(dp,REG_DP_MISC1_MISC0,DP_MISC0_SYNCHRONOUS_CLK|DP_MISC0_BPC_8);
}

int qcom_dp_try_link(qcom_dp*dp,uint32_t rate_khz,unsigned lanes){
	phy_configure_opts_dp options={
		.link_rate=rate_khz/100U,
		.lanes=lanes,
		.ssc=dp->sink.downspread_supported,
		.set_rate=true,
		.set_lanes=true,
	};
	const char *stage = "controller clocks";
	int r;
	if (qcom_dp_mst_retained(dp))
		return EBUSY;
	r = qcom_dp_mainlink_disable(dp);
	if (r)
		return dp_training_error(dp, "link cleanup", r);
	dp->selected_rate_khz=rate_khz;
	dp->selected_lanes=lanes;
	if (dp->phy_powered) {
		r = phy_power_off_checked(dp->dp_phy);
		if (r)
			return dp_training_error(dp, "PHY power off", r);
		dp->phy_powered = false;
	}
	r = phy_configure(dp->dp_phy, &options);
	if (r)
		return dp_training_error(dp, "PHY configuration", r);
	r = phy_power_on(dp->dp_phy);
	if (r)
		return dp_training_error(dp, "PHY power on", r);
	dp->phy_powered=true;
	r = dp_set_controller_clocks(dp, rate_khz);
	if (!r)
		r = qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_LINK);
	if (r)
		goto fail;
	qcom_dp_mainlink_enable(dp);
	stage = "controller reset";
	r = dp_reset_training_controller(dp);
	if (r)
		goto fail;
	qcom_dp_source_link_config(dp);
	stage = "sink configuration";
	r = dp_sink_link_config(dp);
	if (r)
		goto fail;
	stage = "link training";
	r = dp_train_link(dp);
	if (r)
		goto fail;
	dp->sink.current_rate_khz=rate_khz;
	dp->sink.current_lanes=lanes;
	dp->sink.configured=true;
	dp->trained=true;
	return 0;
fail:
	dp_training_error(dp, stage, r);
	{
		int cleanup = qcom_dp_mainlink_disable(dp);

		if (cleanup)
			return dp_training_error(dp, "failed link cleanup", cleanup);
	}
	if (dp->phy_powered) {
		int cleanup = phy_power_off_checked(dp->dp_phy);

		if (cleanup)
			return dp_training_error(dp, "failed PHY cleanup", cleanup);
		dp->phy_powered = false;
	}
	dp->trained=false;
	dp->sink.configured=false;
	return r;
}
