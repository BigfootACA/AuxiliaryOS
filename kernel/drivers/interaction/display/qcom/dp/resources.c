/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

bool qcom_dp_irq(unsigned irq,void*arg){
	qcom_dp*dp=arg;
	uint32_t raw;
	uint32_t aux_irq;
	uint32_t stream_irq;
	uint32_t hpd;
	uint32_t events;
	unsigned int trace;
	bool handled=false;
	if(unlikely(!dp))return false;
	trace = qcom_display_irq_trace_begin(&dp->irq_trace_count);
	if (trace)
		dev_info(dp->dev, "dp-irq %u irq=%u read AHB status phases=%#x", trace, irq,
			 dp->clock_phases);
	raw = qcom_dp_ahb_read(dp, REG_DP_INTR_STATUS);
	aux_irq = raw & DP_AUX_IRQS;
	if(aux_irq){
		if (trace)
			dev_info(dp->dev, "dp-irq %u AHB raw=%#x write ack=%#x", trace, raw,
				 aux_irq);
		qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS,DP_AUX_IRQS,aux_irq);
		if(__atomic_load_n(&dp->aux_busy,__ATOMIC_ACQUIRE))
			__atomic_store_n(&dp->aux_status,aux_irq,__ATOMIC_RELEASE);
		handled=true;
	}
	if (trace)
		dev_info(dp->dev, "dp-irq %u AHB raw=%#x acked=%#x", trace, raw, aux_irq);
	if (trace)
		dev_info(dp->dev, "dp-irq %u read AHB status2", trace);
	raw = qcom_dp_ahb_read(dp, REG_DP_INTR_STATUS2);
	stream_irq = raw & DP_STREAM_IRQS & (raw >> DP_INTR_MASK_SHIFT);
	if(stream_irq){
		if (trace)
			dev_info(dp->dev, "dp-irq %u AHB2 raw=%#x write ack=%#x", trace, raw,
				 stream_irq);
		qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS,stream_irq);
		handled=true;
	}
	if (trace)
		dev_info(dp->dev, "dp-irq %u AHB2 raw=%#x acked=%#x", trace, raw, stream_irq);
	if (trace && dp->ahb.length >= REG_DP_INTR_STATUS5 + sizeof(uint32_t))
		dev_info(dp->dev, "dp-irq %u MST VCPF raw=%#x", trace,
			 qcom_dp_ahb_read(dp, REG_DP_INTR_STATUS5));
	if (trace)
		dev_info(dp->dev, "dp-irq %u read AUX HPD status", trace);
	hpd=qcom_dp_aux_read(dp,REG_DP_HPD_INT_STATUS);
	events=hpd&DP_HPD_IRQS;
	if(events){
		if (trace)
			dev_info(dp->dev, "dp-irq %u HPD raw=%#x write ack=%#x", trace, hpd,
				 events);
		qcom_dp_aux_write(dp,REG_DP_HPD_INT_ACK,events);
		if (trace)
			dev_info(dp->dev, "dp-irq %u HPD raw=%#x acked=%#x", trace, hpd, events);
		if (dp->virtual_hpd) {
			if (trace)
				dev_info(dp->dev, "dp-irq %u return virtual HPD", trace);
			return true;
		}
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
	if (trace)
		dev_info(dp->dev, "dp-irq %u return HPD=%#x events=%#x handled=%u", trace,
			 hpd, events, handled);
	return handled;
}

static device_mem*dp_resource_index(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

/* Mainline lists P1 after P0; downstream names it among PHY regions. */
static int dp_map_stream_resources(qcom_dp *dp)
{
	static const char *const names[QCOM_DP_MAX_STREAMS - 1] = { "dp_p1" };
	fdt tree = of_node_get_fdt(&dp->dev->of);
	bool named = tree && fdt_getprop(tree, dp->dev->of.node, "reg-names", NULL);

	for (unsigned int i = 0; i < QCOM_DP_MAX_STREAMS - 1; i++) {
		device_mem *resource;
		int index = 4 + (int)i;

		if (named)
			index = fdt_stringlist_search(tree, dp->dev->of.node, "reg-names",
						      names[i]);
		if (index < 0)
			continue;
		resource = dp_resource_index(dp->dev, (unsigned int)index);
		if (!resource)
			continue;
		if (resource->length > SIZE_MAX || resource->length < DP_P0_MIN_SIZE)
			return ERANGE;
		dp->streams[i].regs = (qcom_dp_region) {
			(uint8_t *)(uintptr_t)resource->base, (size_t)resource->length
		};
	}
	return 0;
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
	return dp_map_stream_resources(dp);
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

int qcom_dp_clock_phase_for_name(const char *name)
{
	if (!name)
		return -EINVAL;
	if (!strncmp(name, "core_", 5))
		return QCOM_DP_CLOCK_CORE;
	if (!strncmp(name, "ctrl_", 5) || !strncmp(name, "link_", 5))
		return QCOM_DP_CLOCK_LINK;
	if (!strcmp(name, "stream_pixel") || !strcmp(name, "stream_0_pixel") ||
	    !strncmp(name, "strm0_", 6))
		return QCOM_DP_CLOCK_STREAM0;
	if (!strcmp(name, "stream_1_pixel") || !strncmp(name, "strm1_", 6))
		return QCOM_DP_CLOCK_STREAM1;
	if (!strcmp(name, "stream_2_pixel") || !strncmp(name, "strm2_", 6))
		return QCOM_DP_CLOCK_STREAM2;
	if (!strcmp(name, "stream_3_pixel") || !strncmp(name, "strm3_", 6))
		return QCOM_DP_CLOCK_STREAM3;
	return -EINVAL;
}

int qcom_dp_disable_clocks(qcom_dp *dp, enum qcom_dp_clock_phase phase)
{
	int r;

	if (!dp || (unsigned int)phase >= QCOM_DP_CLOCK_PHASE_COUNT)
		return EINVAL;
	if (dp->tpg_active && (phase <= QCOM_DP_CLOCK_LINK || phase == QCOM_DP_CLOCK_STREAM0)) {
		r = qcom_dp_tpg_stop(dp);
		if (r)
			return r;
	}
	for (unsigned int i = dp->clock_count; i > 0; i--) {
		unsigned int index = i - 1;

		if (dp->clock_phase[index] != phase || !(dp->clock_enabled & BIT(index)))
			continue;
		clk_disable_unprepare(dp->clocks[index]);
		dp->clock_enabled &= ~BIT(index);
	}
	dp->clock_phases &= ~BIT(phase);
	return 0;
}

int qcom_dp_enable_clocks(qcom_dp *dp, enum qcom_dp_clock_phase phase)
{
	uint32_t previous;
	int r;

	if (!dp || (unsigned int)phase >= QCOM_DP_CLOCK_PHASE_COUNT)
		return EINVAL;
	if (dp->clock_phases & BIT(phase))
		return 0;
	if (phase != QCOM_DP_CLOCK_CORE &&
	    (!dp->phy_powered || !(dp->clock_phases & BIT(QCOM_DP_CLOCK_CORE))))
		return EAGAIN;
	if (phase >= QCOM_DP_CLOCK_STREAM0 &&
	    (!dp->trained || !(dp->clock_phases & BIT(QCOM_DP_CLOCK_LINK))))
		return EAGAIN;
	previous = dp->clock_enabled;
	for (unsigned int i = 0; i < dp->clock_count; i++) {
		clk_hw *hw;

		if (dp->clock_phase[i] != phase || (dp->clock_enabled & BIT(i)))
			continue;
		hw = dp->clocks[i]->hw;
		r = clk_prepare_enable(dp->clocks[i]);
		if (r) {
			dev_error(dp->dev, "DP clock %u (%s) enable failed: %s", i,
				  hw && hw->name ? hw->name : "unnamed", strerror(r));
			for (unsigned int j = i; j > 0; j--)
				if ((dp->clock_enabled & BIT(j - 1)) && !(previous & BIT(j - 1))) {
					clk_disable_unprepare(dp->clocks[j - 1]);
					dp->clock_enabled &= ~BIT(j - 1);
				}
			return r;
		}
		dp->clock_enabled |= BIT(i);
	}
	dp->clock_phases |= BIT(phase);
	return 0;
}

int qcom_dp_get_clocks(qcom_dp *dp)
{
	int count = of_count_string(&dp->dev->of, "clock-names");

	if (count < 0 && count != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (count > (int)ARRAY_SIZE(dp->clocks))
		return E2BIG;
	for (int i = 0; i < count; i++) {
		const char *name = of_read_string_index(&dp->dev->of, "clock-names", i, NULL);
		int phase = qcom_dp_clock_phase_for_name(name);

		if (phase < 0)
			return -phase;
		dp->clocks[i] = clk_get_index(dp->dev, (unsigned int)i);
		if (!dp->clocks[i])
			return errno ? errno : EPROBE_DEFER;
		dp->clock_phase[i] = phase;
		dp->clock_count++;
		if (!strcmp(name, "ctrl_link") || !strcmp(name, "link_clk_src"))
			dp->link_clock = dp->clocks[i];
		else if (!strcmp(name, "ctrl_link_iface") || !strcmp(name, "link_iface_clk"))
			dp->link_iface_clock = dp->clocks[i];
		else if (!strcmp(name, "stream_pixel") || !strcmp(name, "stream_0_pixel") ||
			 !strcmp(name, "strm0_pixel_clk"))
			dp->pixel_clock = dp->clocks[i];
		else if (!strcmp(name, "stream_1_pixel") || !strcmp(name, "strm1_pixel_clk"))
			dp->streams[0].pixel_clock = dp->clocks[i];
	}
	return qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_CORE);
}

int qcom_dp_put_clocks(qcom_dp *dp)
{
	int r;

	if (!dp)
		return EINVAL;
	for (unsigned int phase = QCOM_DP_CLOCK_PHASE_COUNT; phase > 0; phase--) {
		r = qcom_dp_disable_clocks(dp, phase - 1);
		if (r)
			return r;
	}
	for(unsigned i=0;i<dp->clock_count;i++){
		clk_put(dp->clocks[i]);
		dp->clocks[i]=NULL;
	}
	dp->clock_count=0;
	dp->link_clock=NULL;
	dp->link_iface_clock=NULL;
	dp->pixel_clock=NULL;
	for (unsigned int i = 0; i < QCOM_DP_MAX_STREAMS - 1; i++)
		dp->streams[i].pixel_clock = NULL;
	return 0;
}

void qcom_dp_hardware_init(qcom_dp*dp){
	uint32_t reset=qcom_dp_ahb_read(dp,REG_DP_SW_RESET);
	qcom_dp_ahb_write(dp,REG_DP_SW_RESET,reset|DP_SW_RESET);
	usleep(1000);
	qcom_dp_ahb_write(dp,REG_DP_SW_RESET,reset&~DP_SW_RESET);
	qcom_dp_aux_reset(dp);
	qcom_dp_aux_set_enabled(dp,true);
	qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS,
		(DP_AUX_IRQS<<DP_INTR_MASK_SHIFT)|(DP_AUX_IRQS<<DP_INTR_ACK_SHIFT));
	/* Stream readiness is polled; its ISR must not consume IDLE completion. */
	qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS<<DP_INTR_ACK_SHIFT);
	if(dp->ahb.length>=REG_DP_INTR_STATUS5+sizeof(uint32_t)){
		if(dp->diagnostics)
			dev_info(dp->dev,"DP inherited MST VCPF status %#x",
				qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS5));
		qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS5,DP_MST_VCPF_IRQS<<DP_INTR_ACK_SHIFT);
	}
	qcom_dp_aux_write(dp,REG_DP_HPD_REFTIMER,DP_HPD_REFTIMER_ENABLE|1000U);
	qcom_dp_aux_write(dp,REG_DP_HPD_EVENT_TIME_0,DP_HPD_EVENT_TIME_0);
	qcom_dp_aux_write(dp,REG_DP_HPD_EVENT_TIME_1,DP_HPD_EVENT_TIME_1);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_ACK,DP_HPD_IRQS);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_MASK,DP_HPD_IRQS);
	qcom_dp_aux_write(dp,REG_DP_HPD_CTRL,DP_HPD_CTRL_ENABLE);
	dp->connected=dp->variant->edp||(qcom_dp_aux_read(dp,REG_DP_HPD_INT_STATUS)&DP_HPD_STATE_MASK)==DP_HPD_STATE_CONNECTED;
}
