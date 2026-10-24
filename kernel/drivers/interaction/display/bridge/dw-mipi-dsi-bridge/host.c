/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Reusable Synopsys DesignWare MIPI-DSI host controller. */

#define TAG "dw-mipi-dsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include"dw-mipi-dsi-internal.h"

uint32_t dw_read(dw_mipi_dsi*dsi,unsigned reg){
	return mmio_read32(dsi->base+reg);
}

void dw_write(dw_mipi_dsi*dsi,unsigned reg,uint32_t value){
	mmio_write32(dsi->base+reg,value);
}

int dw_wait_bits(dw_mipi_dsi*dsi,unsigned reg,uint32_t mask,uint32_t expected,unsigned timeout_us){
	while(timeout_us--){
		if((dw_read(dsi,reg)&mask)==expected)return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

unsigned dw_format_bpp(uint32_t format){
	switch(format){
	case MIPI_DSI_FMT_RGB888:
	case MIPI_DSI_FMT_RGB666:return 24;
	case MIPI_DSI_FMT_RGB666_PACKED:return 18;
	case MIPI_DSI_FMT_RGB565:return 16;
	case MIPI_DSI_FMT_RGB101010:return 30;
	default:return 0;
	}
}

static bool dw_packet_is_long(uint8_t type,size_t length){
	switch(type&0x3fU){
	case MIPI_DSI_NULL_PACKET:
	case MIPI_DSI_BLANKING_PACKET:
	case MIPI_DSI_GENERIC_LONG_WRITE:
	case MIPI_DSI_DCS_LONG_WRITE:
	case MIPI_DSI_PICTURE_PARAMETER_SET:return true;
	default:return length>2U;
	}
}

static void dw_message_config(dw_mipi_dsi*dsi){
	uint32_t value=0,video;
	dw_write(dsi,DSI_DPI_LP_CMD_TIM,DSI_OUTVACT_LPCMD(16)|DSI_INVACT_LPCMD(4));
	if(dsi->mode_flags&MIPI_DSI_MODE_LPM)value=DSI_CMD_MODE_ALL_LP;
	dw_write(dsi,DSI_CMD_MODE_CFG,value);
	video=dw_read(dsi,DSI_VID_MODE_CFG);
	if(dsi->mode_flags&MIPI_DSI_MODE_LPM)video|=DSI_ENABLE_LOW_POWER_CMD;
	else video&=~DSI_ENABLE_LOW_POWER_CMD;
	dw_write(dsi,DSI_VID_MODE_CFG,video);
}

static int dw_write_header(dw_mipi_dsi*dsi,uint32_t header){
	uint32_t empty=DSI_GEN_CMD_EMPTY|DSI_GEN_PLD_W_EMPTY;
	CHKRET(dw_wait_bits(dsi,DSI_CMD_PKT_STATUS,DSI_GEN_CMD_FULL,0,DSI_CMD_TIMEOUT_US));
	dw_write(dsi,DSI_GEN_HDR,header);
	return dw_wait_bits(dsi,DSI_CMD_PKT_STATUS,empty,empty,DSI_CMD_TIMEOUT_US);
}

static int dw_write_packet_one(dw_mipi_dsi*dsi,uint8_t channel,uint8_t type,const void*tx,size_t tx_len){
	const uint8_t*payload=tx;
	uint32_t header=(uint32_t)(type&0x3fU)|((uint32_t)(channel&3U)<<6);
	bool is_long=dw_packet_is_long(type,tx_len);
	if(is_long){
		for(size_t offset=0;offset<tx_len;offset+=4U){
			uint32_t word=0;
			CHKRET(dw_wait_bits(dsi,DSI_CMD_PKT_STATUS,DSI_GEN_PLD_W_FULL,0,DSI_CMD_TIMEOUT_US));
			for(unsigned i=0;i<4U&&offset+i<tx_len;i++)
				word|=(uint32_t)payload[offset+i]<<(i*8U);
			dw_write(dsi,DSI_GEN_PLD_DATA,word);
		}
		header|=(uint32_t)tx_len<<8;
	}else{
		if(tx_len)header|=(uint32_t)payload[0]<<8;
		if(tx_len>1U)header|=(uint32_t)payload[1]<<16;
	}
	return dw_write_header(dsi,header);
}

static int dw_read_packet(dw_mipi_dsi*dsi,void*rx,size_t rx_len){
	uint8_t*data=rx;
	CHKRET(dw_wait_bits(dsi,DSI_CMD_PKT_STATUS,DSI_GEN_RD_CMD_BUSY,0,DSI_CMD_TIMEOUT_US));
	for(size_t offset=0;offset<rx_len;offset+=4U){
		uint32_t word;
		CHKRET(dw_wait_bits(dsi,DSI_CMD_PKT_STATUS,DSI_GEN_PLD_R_EMPTY,0,DSI_CMD_TIMEOUT_US));
		word=dw_read(dsi,DSI_GEN_PLD_DATA);
		for(unsigned i=0;i<4U&&offset+i<rx_len;i++)
			data[offset+i]=(uint8_t)(word>>(i*8U));
	}
	return 0;
}

static int dw_host_attach(display_mipi_dsi_host*host,unsigned lanes,uint32_t format,uint32_t mode_flags){
	dw_mipi_dsi*dsi=host?host->private:NULL;
	int r;
	if(unlikely(!dsi||!lanes||lanes>dsi->data.max_data_lanes||!dw_format_bpp(format)))RET(EINVAL);
	if(dsi->powered&&(lanes!=dsi->lanes||format!=dsi->format||mode_flags!=dsi->mode_flags))RET(EBUSY);
	if(dsi->attached)return lanes==dsi->lanes&&format==dsi->format&&
		mode_flags==dsi->mode_flags?0:EBUSY;
	if(dsi->data.host_attach&&(r=dsi->data.host_attach(dsi->data.private,lanes,format,mode_flags))!=0)return r;
	dsi->lanes=lanes,dsi->format=format,dsi->mode_flags=mode_flags;
	dsi->attached=true;
	if(dsi->slave)dsi->slave->lanes=lanes,dsi->slave->format=format,dsi->slave->mode_flags=mode_flags;
	return 0;
}

static void dw_host_detach(display_mipi_dsi_host*host){
	dw_mipi_dsi*dsi=host?host->private:NULL;
	if(!dsi||!dsi->attached)return;
	if(dsi->data.host_detach)dsi->data.host_detach(dsi->data.private);
	dsi->attached=false;
}

static int dw_host_transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
			    const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	dw_mipi_dsi *dsi = host ? host->private : NULL;
	int r;
	if (!dsi || !dsi->powered || channel > 3U || (!tx && tx_len) || (!rx && rx_len) ||
	    tx_len > DSI_MAX_PACKET || rx_len > DSI_MAX_PACKET)
		return -EINVAL;
	r = mutex_lock(&dsi->transfer_lock);
	if (r)
		return -r;
	dw_message_config(dsi);
	if (dsi->slave)
		dw_message_config(dsi->slave);
	r = dw_write_packet_one(dsi, channel, type, tx, tx_len);
	if (!r && dsi->slave)
		r = dw_write_packet_one(dsi->slave, channel, type, tx, tx_len);
	if (!r && rx_len)
		r = dw_read_packet(dsi, rx, rx_len);
	mutex_unlock(&dsi->transfer_lock);
	return r ? -r : (int)(rx_len ?: tx_len);
}

const display_mipi_dsi_host_ops dw_host_ops={
	.attach=dw_host_attach,
	.detach=dw_host_detach,
	.transfer=dw_host_transfer,
};

static int dw_timing_property(fdt tree,int node,const char*name,uint32_t*value){
	const fdt32_t*data;
	int length;
	if(!(data=fdt_getprop(tree,node,name,&length))||length<4)return ENOENT;
	*value=fdt32_to_cpu(data[length>=12?1:0]);
	return 0;
}

static int dw_parse_timing(fdt tree,int node,display_timing*mode){
	uint32_t clock,hactive,vactive,hfront,hback,hsync;
	uint32_t vfront,vback,vsync,active;
	if(
		dw_timing_property(tree,node,"clock-frequency",&clock)||
		dw_timing_property(tree,node,"hactive",&hactive)||
		dw_timing_property(tree,node,"vactive",&vactive)||
		dw_timing_property(tree,node,"hfront-porch",&hfront)||
		dw_timing_property(tree,node,"hback-porch",&hback)||
		dw_timing_property(tree,node,"hsync-len",&hsync)||
		dw_timing_property(tree,node,"vfront-porch",&vfront)||
		dw_timing_property(tree,node,"vback-porch",&vback)||
		dw_timing_property(tree,node,"vsync-len",&vsync)
	)return ENOENT;
	*mode=(display_timing){
		.clock_khz=(clock+500U)/1000U,
		.hdisplay=hactive,
		.hsync_start=hactive+hfront,
		.hsync_end=hactive+hfront+hsync,
		.htotal=hactive+hfront+hsync+hback,
		.vdisplay=vactive,
		.vsync_start=vactive+vfront,
		.vsync_end=vactive+vfront+vsync,
		.vtotal=vactive+vfront+vsync+vback,
	};
	if(!dw_timing_property(tree,node,"hsync-active",&active)&&active)
		mode->flags|=DISPLAY_TIMING_PHSYNC;
	else mode->flags|=DISPLAY_TIMING_NHSYNC;
	if(!dw_timing_property(tree,node,"vsync-active",&active)&&active)
		mode->flags|=DISPLAY_TIMING_PVSYNC;
	else mode->flags|=DISPLAY_TIMING_NVSYNC;
	return 0;
}

static int dw_panel_node(dw_mipi_dsi*dsi,of_node*panel){
	of_node endpoint,remote;
	fdt tree;
	int child;
	if(
		!of_graph_get_endpoint_by_id(&dsi->dev->of,1,0,&endpoint)&&
		!of_graph_get_remote_endpoint(&endpoint,&remote)&&
		!of_graph_get_remote_port_parent(&endpoint,panel)
	)return 0;
	tree=of_node_get_fdt(&dsi->dev->of);
	if(!tree)return ENODEV;
	fdt_for_each_subnode(child,tree,dsi->dev->of.node){
		if(
			fdt_subnode_offset(tree,child,"panel-timing")>=0||
			fdt_subnode_offset(tree,child,"display-timings")>=0
		){
			*panel=(of_node){
				.fdt=dsi->dev->of.fdt,
				.node=child,
			};
			return 0;
		}
	}
	return ENODEV;
}

int dw_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	dw_mipi_dsi*dsi=connector?connector->private:NULL;
	of_node panel;
	fdt tree;
	int timings,node;
	size_t count=0;
	if(unlikely(!dsi||!modes||!capacity))RET(EINVAL);
	if(dw_panel_node(dsi,&panel))return 0;
	tree=of_node_get_fdt(&panel);
	if(!tree)return 0;
	timings=fdt_subnode_offset(tree,panel.node,"display-timings");
	if(timings>=0){
		fdt_for_each_subnode(node,tree,timings){
			if(count>=capacity)break;
			if(!dw_parse_timing(tree,node,&modes[count]))count++;
		}
	}else{
		node=fdt_subnode_offset(tree,panel.node,"panel-timing");
		if(node>=0&&!dw_parse_timing(tree,node,&modes[0]))count=1;
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	if(count)modes[0].flags|=DISPLAY_TIMING_PREFERRED;
	return (int)count;
}

display_connector_status dw_detect(display_connector*connector){
	dw_mipi_dsi*dsi=connector?connector->private:NULL;
	of_node panel;
	if(!dsi)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	return dw_panel_node(dsi,&panel)?DISPLAY_CONNECTOR_STATUS_DISCONNECTED:
		DISPLAY_CONNECTOR_STATUS_CONNECTED;
}

int dw_mode_valid_one(dw_mipi_dsi*dsi,const display_timing*mode){
	if(
		!dsi||!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||
		mode->hdisplay>mode->hsync_start||mode->hsync_start>mode->hsync_end||
		mode->hsync_end>mode->htotal||mode->vdisplay>mode->vsync_start||
		mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal||
		!dsi->lanes||!dw_format_bpp(dsi->format)
	)RET(EINVAL);
	if(dsi->data.mode_valid)
		return dsi->data.mode_valid(dsi->data.private,mode,dsi->mode_flags,dsi->lanes,dsi->format);
	return 0;
}

static int dw_encoder_valid(display_encoder*encoder,const display_timing*mode){
	dw_mipi_dsi*dsi=encoder?encoder->private:NULL;
	return dw_mode_valid_one(dsi,mode);
}

static int dw_encoder_enable(display_encoder*encoder,const display_timing*mode){
	(void)mode;
	return encoder&&encoder->private?0:EINVAL;
}

static void dw_encoder_disable(display_encoder*encoder){
	(void)encoder;
}

const display_encoder_ops dw_encoder_ops={
	.mode_valid=dw_encoder_valid,
	.atomic_enable=dw_encoder_enable,
	.atomic_disable=dw_encoder_disable,
};
