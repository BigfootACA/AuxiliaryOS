/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm QUPv3 GENI serial-engine shared support, adapted from Linux
 * drivers/soc/qcom/qcom-geni-se.c.
 */

#define TAG "qcom-geni-se"
#include<kernel/soc/qcom/icc-rpmh.h>
#include<kernel/time/timer.h>
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/firmware/firmware.h>
#include<platform.h>

#define DEFAULT_IO_OUTPUT_CTRL_MSK GENI_GENMASK(6,0)
#define DEFAULT_CGC_EN             GENI_GENMASK(6,0)
#define AHB_SEC_SLV_CLK_CGC_ON     BIT(3)
#define DMA_AHB_SLV_CLK_CGC_ON     BIT(2)
#define DMA_TX_CLK_CGC_ON          BIT(1)
#define DMA_RX_CLK_CGC_ON          BIT(0)
#define DMA_RX_EVENT_EN            BIT(0)
#define DMA_TX_EVENT_EN            BIT(1)
#define GENI_M_EVENT_EN            BIT(2)
#define GENI_S_EVENT_EN            BIT(3)
#define DMA_RX_IRQ_EN              BIT(0)
#define DMA_TX_IRQ_EN              BIT(1)
#define GENI_M_IRQ_EN              BIT(2)
#define GENI_S_IRQ_EN              BIT(3)
#define GENI_SE_DMA_DONE_EN        BIT(0)
#define GENI_SE_DMA_EOT_EN         BIT(1)
#define GENI_SE_DMA_AHB_ERR_EN     BIT(2)
#define GENI_SE_DMA_EOT_BUF        BIT(0)

#define NUM_PACKING_VECTORS        4U
#define PACKING_START_SHIFT        5U
#define PACKING_DIR_SHIFT          4U
#define PACKING_LEN_SHIFT          1U
#define PACKING_STOP_BIT           BIT(0)
#define PACKING_VECTOR_SHIFT       10U

static const char*geni_se_bus_clock_names[GENI_MAX_WRAPPER_CLOCKS]={"m-ahb","s-ahb"};
static const char*geni_se_icc_names[]={"qup-core","qup-config","qup-memory"};

device*geni_se_dma_device(geni_se*se){
	if(!se||!se->dev)return NULL;
	if(se->wrapper&&se->wrapper->dev)return se->wrapper->dev;
	return se->dev->parent?:se->dev;
}

static int geni_se_icc_vote(geni_se*se,unsigned index,uint32_t average,uint32_t peak){
	uint64_t started=timer_read_milliseconds();
	int r=icc_set_bw(se->icc_paths[index],average,peak);
	uint64_t elapsed=timer_read_milliseconds()-started;
	if(elapsed>se->icc_max_set_bw_ms)se->icc_max_set_bw_ms=elapsed;
	return r;
}

int geni_se_icc_set_bw(geni_se*se,unsigned index,uint32_t average,uint32_t peak){
	int r;
	if(!se||index>=ARRAY_SIZE(se->icc_paths))return EINVAL;
	if(se->icc_refs&&se->icc_paths[index]&&(r=geni_se_icc_vote(se,index,average,peak))!=0)return r;
	se->icc_average[index]=average,se->icc_peak[index]=peak;
	return 0;
}

int geni_se_icc_set_rate(geni_se*se,uint64_t rate){
	if(!se)return EINVAL;
	if(!se->icc_legacy)return 0;
	/* Legacy QUP memory requests cover a four-byte beat per source clock. */
	if(!rate)return EINVAL;
	if(rate>(uint64_t)UINT32_MAX*250U)return EOVERFLOW;
	return geni_se_icc_set_bw(se,2,se->icc_average[2],(uint32_t)((rate+249U)/250U));
}

int geni_se_icc_disable(geni_se*se){
	int first=0;
	if(!se)return EINVAL;
	if(!se->icc_refs)return 0;
	if(se->icc_refs>1){se->icc_refs--;return 0;}
	for(unsigned i=ARRAY_SIZE(se->icc_paths);i>0;i--)if(se->icc_paths[i-1]){
		int r=geni_se_icc_vote(se,i-1,0,0);
		if(r&&!first)first=r;
	}
	if(!first)se->icc_refs=0;
	return first;
}

int geni_se_icc_enable(geni_se*se){
	int r;
	if(!se)return EINVAL;
	if(se->icc_refs==UINT_MAX)return EOVERFLOW;
	if(se->icc_refs){se->icc_refs++;return 0;}
	se->icc_refs=1;
	for(unsigned i=0;i<ARRAY_SIZE(se->icc_paths);i++)if(se->icc_paths[i]){
		if((r=geni_se_icc_vote(se,i,se->icc_average[i],se->icc_peak[i]))!=0){
			int cleanup=geni_se_icc_disable(se);
			if(cleanup)dev_warn(se->dev,"ICC rollback failed: %s",strerror(cleanup));
			return r;
		}
		dev_dbg(se->dev,"ICC %s voted average %u peak %u kB/s",geni_se_icc_names[i],se->icc_average[i],se->icc_peak[i]);
	}
	return 0;
}

int geni_se_icc_get(geni_se*se){
	fdt tree;
	int names;
	int r;
	if(!se||!se->dev||!se->wrapper||!se->wrapper->dev)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(se->icc_paths);i++)if(se->icc_paths[i])return EBUSY;
	se->icc_legacy=false;
	tree=of_node_get_fdt(&se->dev->of);
	device*wrapper=se->wrapper->dev;
	uint32_t master,slave;
	bool native=tree&&fdt_getprop(tree,se->dev->of.node,"interconnects",NULL);
	if(!native){
		r=of_read_u32(&se->dev->of,"qcom,bus-mas-id",&master);
		if(r==-FDT_ERR_NOTFOUND)r=of_read_u32(&wrapper->of,"qcom,bus-mas-id",&master);
		if(r==-FDT_ERR_NOTFOUND)return 0;
		if(r)return EINVAL;
		r=of_read_u32(&se->dev->of,"qcom,bus-slv-id",&slave);
		if(r==-FDT_ERR_NOTFOUND)r=of_read_u32(&wrapper->of,"qcom,bus-slv-id",&slave);
		if(r)return EINVAL;
		se->icc_legacy=true;
	}else{
		names=fdt_stringlist_count(tree,se->dev->of.node,"interconnect-names");
		if(names<0)return EINVAL;
		if(names<2)return EINVAL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(se->icc_paths);i++){
		errno=0;
		se->icc_paths[i]=native?(i<2?icc_get(se->dev,geni_se_icc_names[i]):
			icc_get_optional(se->dev,geni_se_icc_names[i])):
			qcom_icc_get_legacy(se->dev,master,slave,geni_se_icc_names[i]);
		if(!se->icc_paths[i]&&errno){
			r=errno;
			goto fail;
		}
		se->icc_average[i]=se->icc_peak[i]=1;
	}
	return 0;
fail:
	for(unsigned i=0;i<ARRAY_SIZE(se->icc_paths);i++){
		icc_put(se->icc_paths[i]);
		se->icc_paths[i]=NULL;
	}
	se->icc_legacy=false;
	return r;
}

static inline uint32_t geni_read(geni_se*se,unsigned reg){
	return mmio_read32(se->base+reg);
}

static inline void geni_write(geni_se*se,unsigned reg,uint32_t value){
	mmio_write32(se->base+reg,value);
}

static inline void geni_update(
	geni_se*se,unsigned reg,uint32_t mask,uint32_t value
){
	geni_write(se,reg,(geni_read(se,reg)&~mask)|(value&mask));
}

uint32_t geni_se_get_qup_hw_version(geni_se*se){
	if(!se||!se->wrapper||!se->wrapper->base)return 0;
	return mmio_read32(se->wrapper->base+QUPV3_HW_VER_REG);
}

uint32_t geni_se_read_proto(geni_se*se){
	if(!se||!se->base)return GENI_SE_INVALID_PROTO;
	return (geni_read(se,GENI_FW_REVISION_RO)&FW_REV_PROTOCOL_MSK)>>
		FW_REV_PROTOCOL_SHFT;
}

static uint32_t geni_fifo_depth_mask(geni_se*se,bool tx){
	uint32_t version=geni_se_get_qup_hw_version(se);
	unsigned major=GENI_SE_VERSION_MAJOR(version);
	unsigned minor=GENI_SE_VERSION_MINOR(version);
	if((major==3U&&minor>=10U)||major>3U)
		return tx?TX_FIFO_DEPTH_MSK_256_BYTES:RX_FIFO_DEPTH_MSK_256_BYTES;
	return tx?TX_FIFO_DEPTH_MSK:RX_FIFO_DEPTH_MSK;
}

unsigned geni_se_get_tx_fifo_depth(geni_se*se){
	if(!se||!se->base)return 0;
	return (geni_read(se,SE_HW_PARAM_0)&geni_fifo_depth_mask(se,true))>>
		TX_FIFO_DEPTH_SHFT;
}

unsigned geni_se_get_tx_fifo_width(geni_se*se){
	if(!se||!se->base)return 0;
	return (geni_read(se,SE_HW_PARAM_0)&TX_FIFO_WIDTH_MSK)>>
		TX_FIFO_WIDTH_SHFT;
}

unsigned geni_se_get_rx_fifo_depth(geni_se*se){
	if(!se||!se->base)return 0;
	return (geni_read(se,SE_HW_PARAM_1)&geni_fifo_depth_mask(se,false))>>
		RX_FIFO_DEPTH_SHFT;
}

unsigned geni_se_get_rx_fifo_width(geni_se*se){
	if(!se||!se->base)return 0;
	return (geni_read(se,SE_HW_PARAM_1)&RX_FIFO_WIDTH_MSK)>>
		RX_FIFO_WIDTH_SHFT;
}

void geni_se_setup_m_cmd(geni_se*se,uint32_t command,uint32_t params){
	if(se&&se->base)geni_write(se,SE_GENI_M_CMD0,(command<<M_OPCODE_SHFT)|(params&M_PARAMS_MSK));
}

void geni_se_setup_s_cmd(geni_se*se,uint32_t command,uint32_t params){
	uint32_t value;
	if(!se||!se->base)return;
	value=geni_read(se,SE_GENI_S_CMD0)&~(S_OPCODE_MSK|S_PARAMS_MSK);
	geni_write(se,SE_GENI_S_CMD0,value|(command<<S_OPCODE_SHFT)|(params&S_PARAMS_MSK));
}

void geni_se_cancel_m_cmd(geni_se*se){
	if(se&&se->base)geni_write(se,SE_GENI_M_CMD_CTRL_REG,M_GENI_CMD_CANCEL);
}

void geni_se_abort_m_cmd(geni_se*se){
	if(se&&se->base)geni_write(se,SE_GENI_M_CMD_CTRL_REG,M_GENI_CMD_ABORT);
}

void geni_se_cancel_s_cmd(geni_se*se){
	if(se&&se->base)geni_write(se,SE_GENI_S_CMD_CTRL_REG,S_GENI_CMD_CANCEL);
}

void geni_se_abort_s_cmd(geni_se*se){
	if(se&&se->base)geni_write(se,SE_GENI_S_CMD_CTRL_REG,S_GENI_CMD_ABORT);
}

void geni_se_resources_put(geni_se*se){
	if(!se)return;
	if(se->icc_refs){
		se->icc_refs=1;
		int r=geni_se_icc_disable(se);
		if(r)dev_warn(se->dev,"ICC release failed: %s",strerror(r));
	}
	for(unsigned i=0;i<ARRAY_SIZE(se->icc_paths);i++){
		icc_put(se->icc_paths[i]);
		se->icc_paths[i]=NULL;
	}
	se->icc_refs=0,se->icc_legacy=false;
	for(unsigned i=0;i<GENI_MAX_WRAPPER_CLOCKS;i++)if(se->bus_clocks[i]){
		clk_put(se->bus_clocks[i]);
		se->bus_clocks[i]=NULL;
	}
	if(se->clock){
		clk_put(se->clock);
		se->clock=NULL;
	}
	se->wrapper=NULL;
}

int geni_se_resources_get(geni_se*se){
	int r;
	if(!se||!se->dev||se->wrapper||se->clock)return EINVAL;
	if((r=geni_se_find_wrapper(se->dev,&se->wrapper))!=0)return r;
	if(!(se->clock=geni_se_get_clock(se->dev))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	for(unsigned i=0;i<GENI_MAX_WRAPPER_CLOCKS;i++){
		errno=0;
		se->bus_clocks[i]=clk_get_optional(se->dev,geni_se_bus_clock_names[i]);
		if(!se->bus_clocks[i]&&errno){
			r=errno;
			goto fail;
		}
	}
	if((r=geni_se_icc_get(se))!=0)goto fail;
	return 0;
fail:
	geni_se_resources_put(se);
	return r;
}

static void geni_se_irq_clear(geni_se*se){
	geni_write(se,SE_GSI_EVENT_EN,0);
	geni_write(se,SE_GENI_M_IRQ_CLEAR,UINT32_MAX);
	geni_write(se,SE_GENI_S_IRQ_CLEAR,UINT32_MAX);
	geni_write(se,SE_DMA_TX_IRQ_CLR,UINT32_MAX);
	geni_write(se,SE_DMA_RX_IRQ_CLR,UINT32_MAX);
	geni_write(se,SE_IRQ_EN,0);
}

int geni_se_init(geni_se*se,unsigned rx_watermark,unsigned rx_rfr){
	uint32_t value;
	if(!se||!se->base||rx_watermark>0x3fU||rx_rfr>0x3fU)return EINVAL;
	geni_se_irq_clear(se);
	geni_update(se,SE_GENI_CGC_CTRL,DEFAULT_CGC_EN,DEFAULT_CGC_EN);
	geni_update(
		se,SE_DMA_GENERAL_CFG,
		AHB_SEC_SLV_CLK_CGC_ON|DMA_AHB_SLV_CLK_CGC_ON|
		DMA_TX_CLK_CGC_ON|DMA_RX_CLK_CGC_ON,
		AHB_SEC_SLV_CLK_CGC_ON|DMA_AHB_SLV_CLK_CGC_ON|
		DMA_TX_CLK_CGC_ON|DMA_RX_CLK_CGC_ON
	);
	geni_write(se,GENI_OUTPUT_CTRL,DEFAULT_IO_OUTPUT_CTRL_MSK);
	geni_write(se,GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
	value=geni_read(se,SE_IRQ_EN)|GENI_M_IRQ_EN|GENI_S_IRQ_EN|
		DMA_TX_IRQ_EN|DMA_RX_IRQ_EN;
	geni_write(se,SE_IRQ_EN,value);
	geni_update(se,SE_GENI_DMA_MODE_EN,GENI_DMA_MODE_EN,0);
	geni_write(se,SE_GSI_EVENT_EN,0);
	geni_write(se,SE_GENI_RX_WATERMARK_REG,rx_watermark);
	geni_write(se,SE_GENI_RX_RFR_WATERMARK_REG,rx_rfr);
	geni_write(se,SE_GENI_M_IRQ_EN,geni_read(se,SE_GENI_M_IRQ_EN)|M_COMMON_GENI_M_IRQ_EN);
	geni_write(se,SE_GENI_S_IRQ_EN,geni_read(se,SE_GENI_S_IRQ_EN)|S_COMMON_GENI_S_IRQ_EN);
	return 0;
}

int geni_se_select_mode(geni_se*se,geni_se_xfer_mode mode){
	uint32_t protocol,value;
	if(!se||!se->base)return EINVAL;
	if(mode!=GENI_SE_FIFO&&mode!=GENI_SE_DMA&&mode!=GENI_GPI_DMA)
		return EINVAL;
	geni_se_irq_clear(se);
	protocol=geni_se_read_proto(se);
	if(protocol!=GENI_SE_UART){
		value=geni_read(se,SE_GENI_M_IRQ_EN);
		if(mode==GENI_SE_FIFO)
			value|=M_CMD_DONE_EN|M_TX_FIFO_WATERMARK_EN|M_RX_FIFO_WATERMARK_EN|M_RX_FIFO_LAST_EN;
		else value&=~(M_CMD_DONE_EN|M_TX_FIFO_WATERMARK_EN|M_RX_FIFO_WATERMARK_EN|M_RX_FIFO_LAST_EN);
		geni_write(se,SE_GENI_M_IRQ_EN,value);
	}
	if(mode==GENI_GPI_DMA){
		geni_write(se,SE_IRQ_EN,0);
		geni_write(se,SE_GENI_DMA_MODE_EN,GENI_DMA_MODE_EN);
		geni_write(se,SE_GSI_EVENT_EN,DMA_RX_EVENT_EN|DMA_TX_EVENT_EN|GENI_M_EVENT_EN|GENI_S_EVENT_EN);
	}else{
		geni_write(se,SE_IRQ_EN,GENI_M_IRQ_EN|GENI_S_IRQ_EN|DMA_TX_IRQ_EN|DMA_RX_IRQ_EN);
		geni_update(se,SE_GENI_DMA_MODE_EN,GENI_DMA_MODE_EN,mode==GENI_SE_DMA?GENI_DMA_MODE_EN:0);
		geni_write(se,SE_GSI_EVENT_EN,0);
	}
	return 0;
}

int geni_se_config_packing(
	geni_se*se,unsigned bits_per_word,unsigned packed_words,bool msb_to_lsb,bool tx,bool rx
){
	uint32_t vectors[NUM_PACKING_VECTORS]={0},config0,config1;
	int index,delta;
	unsigned ceil_bits,iterations,remaining;
	if(!se||!se->base||!bits_per_word||bits_per_word>32U||!packed_words||(!tx&&!rx))return EINVAL;
	ceil_bits=(bits_per_word+7U)&~7U;
	if(packed_words>(NUM_PACKING_VECTORS*8U)/ceil_bits)return ERANGE;
	iterations=ceil_bits*packed_words/8U;
	if(!iterations||iterations>NUM_PACKING_VECTORS)return ERANGE;
	index=msb_to_lsb?(int)bits_per_word-1:0;
	delta=msb_to_lsb?-8:8;
	remaining=bits_per_word;
	for(unsigned i=0;i<iterations;i++){
		unsigned length=MIN(remaining,8U)-1U;
		vectors[i]=(uint32_t)index<<PACKING_START_SHIFT;
		vectors[i]|=(uint32_t)msb_to_lsb<<PACKING_DIR_SHIFT;
		vectors[i]|=length<<PACKING_LEN_SHIFT;
		if(remaining<=8U){
			index=(int)((i+1U)*8U)+(msb_to_lsb?(int)bits_per_word-1:0);
			remaining=bits_per_word;
		}else{
			index+=delta;
			remaining-=8U;
		}
	}
	vectors[iterations-1U]|=PACKING_STOP_BIT;
	config0=vectors[0]|(vectors[1]<<PACKING_VECTOR_SHIFT);
	config1=vectors[2]|(vectors[3]<<PACKING_VECTOR_SHIFT);
	if(tx){
		geni_write(se,SE_GENI_TX_PACKING_CFG0,config0);
		geni_write(se,SE_GENI_TX_PACKING_CFG1,config1);
	}
	if(rx){
		geni_write(se,SE_GENI_RX_PACKING_CFG0,config0);
		geni_write(se,SE_GENI_RX_PACKING_CFG1,config1);
	}
	geni_write(se,SE_GENI_BYTE_GRAN,bits_per_word/16U);
	return 0;
}

int geni_se_resources_on(geni_se*se){
	unsigned wrapper_enabled=0,bus_index=0;
	int r;
	if(!se||!se->dev||!se->wrapper||!se->clock)return EINVAL;
	if((r=geni_se_icc_set_rate(se,clk_get_rate(se->clock)))!=0)return r;
	if((r=geni_se_icc_enable(se))!=0)return r;
	for(;wrapper_enabled<se->wrapper->num_clocks;wrapper_enabled++)
		if((r=clk_prepare_enable(se->wrapper->clocks[wrapper_enabled]))!=0)goto fail;
	for(;bus_index<GENI_MAX_WRAPPER_CLOCKS;bus_index++)if(se->bus_clocks[bus_index])
		if((r=clk_prepare_enable(se->bus_clocks[bus_index]))!=0)goto fail;
	if((r=clk_prepare_enable(se->clock))!=0)goto fail;
	if((r=pinctrl_apply_default(se->dev))!=0){
		clk_disable_unprepare(se->clock);
		goto fail;
	}
	return 0;
fail:
	while(bus_index)if(se->bus_clocks[--bus_index])clk_disable_unprepare(se->bus_clocks[bus_index]);
	while(wrapper_enabled)clk_disable_unprepare(se->wrapper->clocks[--wrapper_enabled]);
	(void)geni_se_icc_disable(se);
	return r;
}

int geni_se_resources_off(geni_se*se){
	int r;
	if(!se||!se->dev||!se->wrapper||!se->clock)return EINVAL;
	r=pinctrl_select_state(se->dev,"sleep");
	if(r==ENOENT)r=0;
	clk_disable_unprepare(se->clock);
	for(unsigned i=GENI_MAX_WRAPPER_CLOCKS;i>0;i--)if(se->bus_clocks[i-1U])
		clk_disable_unprepare(se->bus_clocks[i-1U]);
	for(unsigned i=se->wrapper->num_clocks;i>0;i--)
		clk_disable_unprepare(se->wrapper->clocks[i-1U]);
	int cleanup=geni_se_icc_disable(se);
	if(!r)r=cleanup;
	return r;
}

static int geni_clk_table_from_opp(geni_se*se){
	of_phandle_args args;
	fdt tree;
	int node;
	if(of_parse_phandle_with_fixed_args(&se->dev->of,"operating-points-v2",0,0,&args)!=0)return ENOENT;
	if(!(tree=of_node_get_fdt(&args.node)))return ENODEV;
	for(
		node=fdt_first_subnode(tree,args.node.node);
		node>=0&&se->num_clk_levels<GENI_MAX_CLK_LEVELS;
		node=fdt_next_subnode(tree,node)
	){
		uint64_t rate;
		unsigned at;
		if(!fdt_is_enabled(tree,node)||fdt_getprop_u64(tree,node,"opp-hz",0,&rate)<0||!rate)continue;
		for(at=0;at<se->num_clk_levels&&se->clk_perf_tbl[at]<rate;at++);
		if(at<se->num_clk_levels&&se->clk_perf_tbl[at]==rate)continue;
		for(unsigned i=se->num_clk_levels;i>at;i--)
			se->clk_perf_tbl[i]=se->clk_perf_tbl[i-1U];
		se->clk_perf_tbl[at]=rate;
		se->num_clk_levels++;
	}
	return se->num_clk_levels?0:ENOENT;
}

static int64_t geni_round_se_clock(geni_se*se,uint64_t wanted){
	clk_hw*parent;
	clk parent_clock;
	int64_t rounded;
	if(!se||!se->clock||!se->clock->hw)return -EINVAL;
	rounded=clk_round_rate(se->clock,wanted);
	if(se->clock->hw->ops&&se->clock->hw->ops->round_rate)return rounded;
	if(!(se->clock->hw->flags&CLK_SET_RATE_PARENT))return rounded;
	parent=clk_get_parent(se->clock);
	if(!parent)return rounded;
	memzero(&parent_clock,sizeof(parent_clock));
	parent_clock.hw=parent;
	parent_clock.consumer=se->dev;
	return clk_round_rate(&parent_clock,wanted);
}

int geni_se_clk_tbl_get(geni_se*se,const uint64_t**table){
	uint64_t wanted=1;
	if(!se||!se->dev||!se->clock||!table)return EINVAL;
	if(se->num_clk_levels){
		*table=se->clk_perf_tbl;
		return 0;
	}
	(void)geni_clk_table_from_opp(se);
	if(!se->num_clk_levels)for(unsigned i=0;i<GENI_MAX_CLK_LEVELS;i++){
		int64_t rounded=geni_round_se_clock(se,wanted);
		if(rounded<=0||(i&&se->clk_perf_tbl[i-1U]==(uint64_t)rounded))break;
		se->clk_perf_tbl[se->num_clk_levels++]=(uint64_t)rounded;
		if((uint64_t)rounded==UINT64_MAX)break;
		wanted=(uint64_t)rounded+1U;
	}
	if(!se->num_clk_levels)return ENOTSUP;
	*table=se->clk_perf_tbl;
	return 0;
}

int geni_se_clk_freq_match(
	geni_se*se,uint64_t requested,unsigned*index,uint64_t*source,bool exact
){
	const uint64_t*table;
	uint64_t best_delta=UINT64_MAX;
	int r;
	if(!requested||!index||!source)return EINVAL;
	if((r=geni_se_clk_tbl_get(se,&table))!=0)return r;
	for(unsigned i=0;i<se->num_clk_levels;i++){
		uint64_t divisor=table[i]/requested+(table[i]%requested!=0U);
		uint64_t actual,delta;
		if(!divisor)continue;
		actual=table[i]/divisor;
		if(actual>requested)continue;
		delta=requested-actual;
		if(delta<best_delta){
			best_delta=delta;
			*index=i;
			*source=table[i];
			if(!delta)break;
		}
	}
	if(best_delta==UINT64_MAX||(exact&&best_delta))return ENOTSUP;
	return 0;
}

void geni_se_tx_init_dma(geni_se*se,dma_addr_t address,size_t length){
	if(!se||!se->base||!length||length>UINT32_MAX)return;
	geni_write(se,SE_DMA_TX_IRQ_EN_SET,GENI_SE_DMA_DONE_EN|GENI_SE_DMA_EOT_EN|GENI_SE_DMA_AHB_ERR_EN);
	geni_write(se,SE_DMA_TX_PTR_L,(uint32_t)address);
	geni_write(se,SE_DMA_TX_PTR_H,(uint32_t)(address>>32));
	geni_write(se,SE_DMA_TX_ATTR,GENI_SE_DMA_EOT_BUF);
	geni_write(se,SE_DMA_TX_LEN,(uint32_t)length);
}

void geni_se_rx_init_dma(geni_se*se,dma_addr_t address,size_t length){
	if(!se||!se->base||!length||length>UINT32_MAX)return;
	geni_write(se,SE_DMA_RX_IRQ_EN_SET,GENI_SE_DMA_DONE_EN|GENI_SE_DMA_EOT_EN|GENI_SE_DMA_AHB_ERR_EN);
	geni_write(se,SE_DMA_RX_PTR_L,(uint32_t)address);
	geni_write(se,SE_DMA_RX_PTR_H,(uint32_t)(address>>32));
	geni_write(se,SE_DMA_RX_ATTR,0);
	geni_write(se,SE_DMA_RX_LEN,(uint32_t)length);
}

int geni_se_tx_dma_prep(
	geni_se*se,void*buffer,size_t length,dma_addr_t*address
){
	device*dma_dev;
	if(!se||!se->dev||!buffer||!length||length>UINT32_MAX||!address)return EINVAL;
	dma_dev=geni_se_dma_device(se);
	*address=dma_map_single(dma_dev,buffer,length,DMA_TO_DEVICE);
	if(*address==UINT64_MAX)return EIO;
	geni_se_tx_init_dma(se,*address,length);
	return 0;
}

int geni_se_rx_dma_prep(
	geni_se*se,void*buffer,size_t length,dma_addr_t*address
){
	device*dma_dev;
	if(!se||!se->dev||!buffer||!length||length>UINT32_MAX||!address)return EINVAL;
	dma_dev=geni_se_dma_device(se);
	*address=dma_map_single(dma_dev,buffer,length,DMA_FROM_DEVICE);
	if(*address==UINT64_MAX)return EIO;
	geni_se_rx_init_dma(se,*address,length);
	return 0;
}

void geni_se_tx_dma_unprep(geni_se*se,dma_addr_t address,size_t length){
	device*dma_dev;
	if(!se||!se->dev||address==UINT64_MAX||!length)return;
	dma_dev=geni_se_dma_device(se);
	dma_unmap_single(dma_dev,address,length,DMA_TO_DEVICE);
}

void geni_se_rx_dma_unprep(geni_se*se,dma_addr_t address,size_t length){
	device*dma_dev;
	if(!se||!se->dev||address==UINT64_MAX||!length)return;
	dma_dev=geni_se_dma_device(se);
	dma_unmap_single(dma_dev,address,length,DMA_FROM_DEVICE);
}

/* QUP firmware segments: ELF32 program headers with Qualcomm MI_PBT flags. */
#define SE_FW_PT_LOAD          1U
#define MI_PBT_PAGE_MODE(x)    (((x)>>20)&1U)
#define MI_PBT_ACCESS_TYPE(x)  (((x)>>21)&7U)
#define MI_PBT_SEGMENT_TYPE(x) (((x)>>24)&7U)
#define MI_PBT_HASH_SEGMENT    2U
#define MI_PBT_NOTUSED_SEGMENT 3U
#define MI_PBT_SHARED_SEGMENT  4U
#define SE_FW_M_IRQ_EN         0x33c0007eU
#define SE_FW_S_IRQ_EN         0x03001e36U
#define SE_FW_DMA_TX_IRQ_EN    0x0000000dU
#define SE_FW_DMA_RX_IRQ_EN    0x0000001dU

typedef struct se_fw_hdr{
	uint32_t magic;
	uint32_t version;
	uint32_t core_version;
	uint16_t serial_protocol;
	uint16_t fw_version;
	uint16_t cfg_version;
	uint16_t fw_size_in_items;
	uint16_t fw_offset;
	uint16_t cfg_size_in_items;
	uint16_t cfg_idx_offset;
	uint16_t cfg_val_offset;
}se_fw_hdr;

static uint32_t se_fw_le32(const uint8_t*data,size_t offset){
	uint32_t value;
	memcpy(&value,data+offset,sizeof(value));
	return value;
}

/* Find the protocol segment, as Linux geni_find_protocol_fw() does. */
static const uint8_t*geni_se_find_firmware(geni_se*se,const firmware*fw,uint32_t protocol,se_fw_hdr*hdr){
	uint32_t phoff,phentsize,phnum;
	if(fw->size<52||memcmp(fw->data,"\177ELF",4)||fw->data[4]!=1)return NULL;
	phoff=se_fw_le32(fw->data,28);
	phentsize=se_fw_le32(fw->data,40)>>16;
	phnum=se_fw_le32(fw->data,44)&0xffffU;
	if(phnum<2||phentsize<32||phoff>fw->size||(uint64_t)phnum*phentsize>fw->size-phoff)return NULL;
	for(uint32_t i=0;i<phnum;i++){
		const uint8_t*ph=fw->data+phoff+(size_t)i*phentsize;
		uint32_t type=se_fw_le32(ph,0),offset=se_fw_le32(ph,4),filesz=se_fw_le32(ph,16);
		uint32_t memsz=se_fw_le32(ph,20),flags=se_fw_le32(ph,24);
		uint32_t items,fw_end,idx_end,val_end;
		if((uint64_t)offset+filesz>fw->size)return NULL;
		if(type!=SE_FW_PT_LOAD||!memsz||filesz<sizeof(*hdr))continue;
		if(MI_PBT_PAGE_MODE(flags)||MI_PBT_SEGMENT_TYPE(flags)==MI_PBT_HASH_SEGMENT||
		   MI_PBT_ACCESS_TYPE(flags)==MI_PBT_NOTUSED_SEGMENT||MI_PBT_ACCESS_TYPE(flags)==MI_PBT_SHARED_SEGMENT)continue;
		memcpy(hdr,fw->data+offset,sizeof(*hdr));
		if(hdr->magic!=SE_FW_MAGIC||hdr->version!=1||hdr->serial_protocol!=protocol)continue;
		/* Linux rounds an odd image up to whole RAM pairs. */
		items=(hdr->fw_size_in_items+1U)&~1U;
		fw_end=hdr->fw_offset+items*4U;
		idx_end=hdr->cfg_idx_offset+hdr->cfg_size_in_items;
		val_end=hdr->cfg_val_offset+hdr->cfg_size_in_items*4U;
		if(items>=SE_FW_MAX_RAM_ITEMS||fw_end>filesz||idx_end>filesz||val_end>filesz){
			dev_warn(se->dev,"QUP firmware segment %u is truncated or too large",i);
			continue;
		}
		hdr->fw_size_in_items=(uint16_t)items;
		return fw->data+offset;
	}
	return NULL;
}

/* Load protocol firmware into a serial engine the boot firmware left empty (Linux geni_load_se_fw()). */
int geni_se_load_firmware(geni_se*se,uint32_t protocol,geni_se_xfer_mode mode){
	const firmware*fw=NULL;
	const uint8_t*segment;
	se_fw_hdr hdr;
	char*name;
	int r;
	if(unlikely(!se||!se->dev||!se->base||!se->wrapper||!se->wrapper->dev||!se->wrapper->base))return EINVAL;
	if(!(name=of_read_string(&se->wrapper->dev->of,"firmware-name",NULL))){
		dev_warn(se->dev,"serial engine has no protocol firmware and the wrapper names none");
		return ENOTSUP;
	}
	r=request_firmware(&fw,name,se->dev);
	if(r){
		/* The initramfs is unpacked after the first probe pass. */
		if(r==ENOENT)r=EPROBE_DEFER;
		else dev_warn(se->dev,"request QUP firmware %s failed: %s",name,strerror(r));
		free(name);
		return r;
	}
	free(name);
	if(!(segment=geni_se_find_firmware(se,fw,protocol,&hdr))){
		dev_warn(se->dev,"QUP firmware has no protocol %u image",protocol);
		release_firmware(fw);
		return ENOENT;
	}
	if((r=geni_se_resources_on(se))!=0){
		release_firmware(fw);
		return r;
	}
	mmio_write32(se->wrapper->base+QUPV3_COMMON_CFG,mmio_read32(se->wrapper->base+QUPV3_COMMON_CFG)|FAST_SWITCH_TO_HIGH_DISABLE);
	mmio_write32(se->wrapper->base+QUPV3_SE_AHB_M_CFG,mmio_read32(se->wrapper->base+QUPV3_SE_AHB_M_CFG)|AHB_M_CLK_CGC_ON);
	mmio_write32(se->wrapper->base+QUPV3_COMMON_CGC_CTRL,mmio_read32(se->wrapper->base+QUPV3_COMMON_CGC_CTRL)|COMMON_CSR_SLV_CLK_CGC_ON);
	geni_write(se,GENI_OUTPUT_CTRL,0);
	geni_update(se,SE_GENI_CGC_CTRL,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF);
	geni_write(se,SE_GENI_CLK_CTRL,0);
	geni_update(se,SE_GENI_CGC_CTRL,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF,0);
	geni_update(
		se,SE_DMA_GENERAL_CFG,
		AHB_SEC_SLV_CLK_CGC_ON|DMA_AHB_SLV_CLK_CGC_ON|DMA_TX_CLK_CGC_ON|DMA_RX_CLK_CGC_ON,
		AHB_SEC_SLV_CLK_CGC_ON|DMA_AHB_SLV_CLK_CGC_ON|DMA_TX_CLK_CGC_ON|DMA_RX_CLK_CGC_ON
	);
	geni_write(se,SE_GENI_CGC_CTRL,DEFAULT_CGC_EN);
	geni_write(se,SE_GENI_INIT_CFG_REVISION,hdr.cfg_version);
	geni_write(se,SE_GENI_S_INIT_CFG_REVISION,hdr.cfg_version);
	for(unsigned i=0;i<hdr.cfg_size_in_items;i++)
		geni_write(se,SE_GENI_CFG_REG0+segment[hdr.cfg_idx_offset+i]*4U,se_fw_le32(segment,hdr.cfg_val_offset+i*4U));
	geni_write(se,SE_GENI_RX_RFR_WATERMARK_REG,geni_se_get_rx_fifo_depth(se)-2U);
	geni_update(se,GENI_OUTPUT_CTRL,DEFAULT_IO_OUTPUT_CTRL_MSK,DEFAULT_IO_OUTPUT_CTRL_MSK);
	if((r=geni_se_select_mode(se,mode))==0){
		geni_write(se,SE_GENI_M_IRQ_EN,SE_FW_M_IRQ_EN);
		geni_write(se,SE_GENI_S_IRQ_EN,SE_FW_S_IRQ_EN);
		geni_write(se,SE_DMA_TX_IRQ_EN_SET,SE_FW_DMA_TX_IRQ_EN);
		geni_write(se,SE_DMA_RX_IRQ_EN_SET,SE_FW_DMA_RX_IRQ_EN);
		geni_write(se,SE_GENI_FW_REVISION,((uint32_t)protocol<<8)|(hdr.fw_version&0xffU));
		geni_write(se,SE_GENI_S_FW_REVISION,((uint32_t)protocol<<8)|(hdr.fw_version&0xffU));
		for(unsigned i=0;i<hdr.fw_size_in_items;i++)
			geni_write(se,SE_GENI_CFG_RAMN+i*4U,se_fw_le32(segment,hdr.fw_offset+i*4U));
		geni_write(se,GENI_FORCE_DEFAULT_REG,1);
		geni_update(se,SE_GENI_CGC_CTRL,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF);
		geni_update(se,SE_GENI_CLK_CTRL,SER_CLK_SEL,SER_CLK_SEL);
		geni_update(se,SE_GENI_CGC_CTRL,PROG_RAM_SCLK_OFF|PROG_RAM_HCLK_OFF,0);
		geni_update(se,SE_DMA_IF_EN,DMA_IF_EN,DMA_IF_EN);
		geni_update(se,SE_FIFO_IF_DISABLE,FIFO_IF_DISABLE,mode==GENI_SE_FIFO?0:FIFO_IF_DISABLE);
		dev_debug(se->dev,"loaded QUP protocol %u firmware 0x%x (%u words)",protocol,hdr.fw_version,hdr.fw_size_in_items);
	}
	(void)geni_se_resources_off(se);
	release_firmware(fw);
	return r;
}
