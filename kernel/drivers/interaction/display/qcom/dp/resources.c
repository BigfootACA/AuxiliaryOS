/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

bool qcom_dp_irq(unsigned irq,void*arg){
	qcom_dp*dp=arg;
	uint32_t aux_irq;
	uint32_t stream_irq;
	uint32_t hpd;
	uint32_t events;
	bool handled=false;
	(void)irq;
	if(unlikely(!dp))return false;
	aux_irq=qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS)&DP_AUX_IRQS;
	if(aux_irq){
		qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS,DP_AUX_IRQS,aux_irq);
		if(__atomic_load_n(&dp->aux_busy,__ATOMIC_ACQUIRE))
			__atomic_store_n(&dp->aux_status,aux_irq,__ATOMIC_RELEASE);
		handled=true;
	}
	stream_irq=qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS2)&DP_STREAM_IRQS;
	if(stream_irq){
		qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS,stream_irq);
		handled=true;
	}
	hpd=qcom_dp_aux_read(dp,REG_DP_HPD_INT_STATUS);
	events=hpd&DP_HPD_IRQS;
	if(events){
		qcom_dp_aux_write(dp,REG_DP_HPD_INT_ACK,events);
		if (dp->virtual_hpd)
			return true;
		dp->connected=dp->variant->edp||(hpd&DP_HPD_STATE_MASK)==DP_HPD_STATE_CONNECTED;
		dp->connector.status=dp->connected?DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
		/* MST sideband replies also raise HPD IRQ; they do not lose training. */
		if (events & (DP_HPD_REPLUG | DP_HPD_UNPLUG))
			dp->link_probed = false;
		if (events & (DP_HPD_REPLUG | DP_HPD_UNPLUG)) {
			dp->trained=false;
			dp->sink.configured=false;
		}
		qcom_dp_events_irq(dp, events);
		handled=true;
	}
	return handled;
}

static device_mem*dp_resource_index(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

int qcom_dp_map_resources(qcom_dp*dp){
	device_mem*resource[4];
	for(unsigned i=0;i<4U;i++)resource[i]=dp_resource_index(dp->dev,i);
	if(!resource[0]||resource[0]->length>SIZE_MAX)return EINVAL;
	if(!resource[1]){
		uint8_t*base;
		if(resource[0]->length<DP_LEGACY_P0_OFFSET+DP_LEGACY_P0_SIZE)return ERANGE;
		base=(uint8_t*)(uintptr_t)resource[0]->base;
		dp->ahb=(qcom_dp_region){base+DP_LEGACY_AHB_OFFSET,DP_LEGACY_AHB_SIZE};
		dp->aux_regs=(qcom_dp_region){base+DP_LEGACY_AUX_OFFSET,DP_LEGACY_AUX_SIZE};
		dp->link_regs=(qcom_dp_region){base+DP_LEGACY_LINK_OFFSET,DP_LEGACY_LINK_SIZE};
		dp->p0=(qcom_dp_region){base+DP_LEGACY_P0_OFFSET,DP_LEGACY_P0_SIZE};
		return 0;
	}
	for(unsigned i=0;i<4U;i++)if(!resource[i]||resource[i]->length>SIZE_MAX)return EINVAL;
	dp->ahb=(qcom_dp_region){(uint8_t*)(uintptr_t)resource[0]->base,(size_t)resource[0]->length};
	dp->aux_regs=(qcom_dp_region){(uint8_t*)(uintptr_t)resource[1]->base,(size_t)resource[1]->length};
	dp->link_regs=(qcom_dp_region){(uint8_t*)(uintptr_t)resource[2]->base,(size_t)resource[2]->length};
	dp->p0=(qcom_dp_region){(uint8_t*)(uintptr_t)resource[3]->base,(size_t)resource[3]->length};
	if(
		dp->ahb.length<DP_AHB_MIN_SIZE||dp->aux_regs.length<DP_AUX_MIN_SIZE||
		dp->link_regs.length<DP_LINK_MIN_SIZE||dp->p0.length<DP_P0_MIN_SIZE
	)return ERANGE;
	return 0;
}

int qcom_dp_parse_lanes(qcom_dp*dp){
	of_node endpoint;
	of_node*properties=&dp->dev->of;
	bool have_endpoint=of_graph_get_endpoint_by_id(&dp->dev->of,1,0,&endpoint)==0;
	int count;
	uint32_t max_rate=0;
	if(have_endpoint)properties=&endpoint;
	count=of_count_u32(properties,"data-lanes");
	if(count<0&&have_endpoint&&count==-FDT_ERR_NOTFOUND){
		properties=&dp->dev->of;
		count=of_count_u32(properties,"data-lanes");
	}
	dp->source_lanes=4U;
	for(unsigned i=0;i<4U;i++)dp->lane_map[i]=(uint8_t)i;
	if(count>=0){
		uint8_t used=0;
		unsigned fill;
		if(count!=1&&count!=2&&count!=4)return EINVAL;
		dp->source_lanes=(unsigned)count;
		for(int i=0;i<count;i++){
			uint32_t lane;
			if(of_read_u32_index(properties,"data-lanes",i,&lane)!=0||lane>=4U||(used&BIT(lane)))return EINVAL;
			dp->lane_map[i]=(uint8_t)lane;
			used|=BIT(lane);
		}
		fill=(unsigned)count;
		for(unsigned lane=0;fill<4U&&lane<4U;lane++)if(!(used&BIT(lane)))dp->lane_map[fill++]=(uint8_t)lane;
	}else if(count!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(have_endpoint){
		count=of_count_u64(&endpoint,"link-frequencies");
		if(count>=0){
			if(!count)return EINVAL;
			for(int i=0;i<count;i++){
				uint64_t frequency;
				if(
					of_read_u64_index(&endpoint,"link-frequencies",i,&frequency)!=0||
					frequency<10000U||frequency/10000U>UINT32_MAX
				)return EINVAL;
				max_rate=MAX(max_rate,(uint32_t)(frequency/10000U));
			}
		}else if(count!=-FDT_ERR_NOTFOUND)return EINVAL;
	}
	if(!max_rate)max_rate=DP_DEFAULT_MAX_RATE_KHZ;
	dp->source_max_rate_khz=MIN(max_rate,dp->variant->max_rate_khz);
	if(!dp->source_max_rate_khz)return EINVAL;
	return 0;
}

int qcom_dp_get_clocks(qcom_dp*dp){
	int count=of_count_string(&dp->dev->of,"clock-names");
	unsigned done=0;
	int r;
	if(count<0)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
	if((unsigned)count>ARRAY_SIZE(dp->clocks))return E2BIG;
	for(int i=0;i<count;i++){
		const char*name=of_read_string_index(&dp->dev->of,"clock-names",i,NULL);
		dp->clocks[i]=clk_get_index(dp->dev,(unsigned)i);
		if(!dp->clocks[i])return errno?:EPROBE_DEFER;
		dp->clock_count++;
		if(name&&!strcmp(name,"ctrl_link"))dp->link_clock=dp->clocks[i];
		else if(name&&!strcmp(name,"ctrl_link_iface"))dp->link_iface_clock=dp->clocks[i];
		else if(name&&(!strcmp(name,"stream_pixel")||!strcmp(name,"stream_0_pixel")))dp->pixel_clock=dp->clocks[i];
	}
	for (; done < dp->clock_count; done++) {
		clk_hw *hw = dp->clocks[done]->hw;

		r = clk_prepare_enable(dp->clocks[done]);
		if (r) {
			dev_error(dp->dev, "DP clock %u (%s) enable failed: %s", done,
				  hw && hw->name ? hw->name : "unnamed", strerror(r));
			goto fail;
		}
	}
	dp->clocks_on=true;
	return 0;
fail:
	while(done)clk_disable_unprepare(dp->clocks[--done]);
	return r;
}

void qcom_dp_put_clocks(qcom_dp*dp){
	if(dp->clocks_on)for(unsigned i=dp->clock_count;i;i--)
		clk_disable_unprepare(dp->clocks[i-1U]);
	dp->clocks_on=false;
	for(unsigned i=0;i<dp->clock_count;i++){
		clk_put(dp->clocks[i]);
		dp->clocks[i]=NULL;
	}
	dp->clock_count=0;
	dp->link_clock=NULL;
	dp->link_iface_clock=NULL;
	dp->pixel_clock=NULL;
}

void qcom_dp_hardware_init(qcom_dp*dp){
	uint32_t reset=qcom_dp_ahb_read(dp,REG_DP_SW_RESET);
	qcom_dp_ahb_write(dp,REG_DP_SW_RESET,reset|DP_SW_RESET);
	usleep(1000);
	qcom_dp_ahb_write(dp,REG_DP_SW_RESET,reset&~DP_SW_RESET);
	qcom_dp_aux_reset(dp);
	qcom_dp_aux_set_enabled(dp,true);
	qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS,DP_AUX_IRQS,0);
	qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS,0);
	qcom_dp_aux_write(dp,REG_DP_HPD_REFTIMER,DP_HPD_REFTIMER_ENABLE|1000U);
	qcom_dp_aux_write(dp,REG_DP_HPD_EVENT_TIME_0,DP_HPD_EVENT_TIME_0);
	qcom_dp_aux_write(dp,REG_DP_HPD_EVENT_TIME_1,DP_HPD_EVENT_TIME_1);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_ACK,DP_HPD_IRQS);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_MASK,DP_HPD_IRQS);
	qcom_dp_aux_write(dp,REG_DP_HPD_CTRL,DP_HPD_CTRL_ENABLE);
	dp->connected=dp->variant->edp||(qcom_dp_aux_read(dp,REG_DP_HPD_INT_STATUS)&DP_HPD_STATE_MASK)==DP_HPD_STATE_CONNECTED;
}
