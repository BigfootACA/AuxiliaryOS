/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Reusable Synopsys DesignWare MIPI-DSI2 host controller. */

#define TAG "dw-mipi-dsi2"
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
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include"dw-mipi-dsi2-internal.h"

uint32_t dsi2_read(dw_mipi_dsi2*dsi,unsigned reg){
	return mmio_read32(dsi->base+reg);
}

void dsi2_write(dw_mipi_dsi2*dsi,unsigned reg,uint32_t value){
	mmio_write32(dsi->base+reg,value);
}

void dsi2_update(dw_mipi_dsi2*dsi,unsigned reg,uint32_t mask,uint32_t value){
	dsi2_write(dsi,reg,(dsi2_read(dsi,reg)&~mask)|(value&mask));
}

int dsi2_wait(dw_mipi_dsi2*dsi,unsigned reg,uint32_t mask,uint32_t expected,unsigned timeout_us){
	while(timeout_us--){
		if((dsi2_read(dsi,reg)&mask)==expected)return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

unsigned dsi2_format_bpp(uint32_t format){
	switch(format){
	case MIPI_DSI_FMT_RGB888:
	case MIPI_DSI_FMT_RGB666:return 24U;
	case MIPI_DSI_FMT_RGB666_PACKED:return 18U;
	case MIPI_DSI_FMT_RGB565:return 16U;
	case MIPI_DSI_FMT_RGB101010:return 30U;
	default:return 0;
	}
}

static bool dsi2_packet_is_long(uint8_t type,size_t length){
	switch(type&0x3fU){
	case MIPI_DSI_NULL_PACKET:
	case MIPI_DSI_BLANKING_PACKET:
	case MIPI_DSI_GENERIC_LONG_WRITE:
	case MIPI_DSI_DCS_LONG_WRITE:
	case MIPI_DSI_PICTURE_PARAMETER_SET:return true;
	default:return length>2U;
	}
}

static int dsi2_wait_cri_idle(dw_mipi_dsi2*dsi){
	return dsi2_wait(dsi,DSI2_CORE_STATUS,DSI2_CRI_BUSY|DSI2_CRI_FIFOS_NOT_EMPTY,0,DSI2_CMD_TIMEOUT_US);
}

static int dsi2_write_packet(dw_mipi_dsi2*dsi,uint8_t channel,uint8_t type,const void*tx,size_t tx_len,bool lpm){
	const uint8_t*payload=tx;
	uint32_t header=(uint32_t)(type&0x3fU)|((uint32_t)(channel&3U)<<6);
	bool is_long=dsi2_packet_is_long(type,tx_len);
	CHKRET(dsi2_wait_cri_idle(dsi));
	if(is_long){
		for(size_t offset=0;offset<tx_len;offset+=4U){
			uint32_t word=0;
			for(unsigned i=0;i<4U&&offset+i<tx_len;i++)
				word|=(uint32_t)payload[offset+i]<<(i*8U);
			dsi2_write(dsi,DSI2_CRI_TX_PLD,word);
		}
		header|=(uint32_t)tx_len<<8;
	}else{
		if(tx_len)header|=(uint32_t)payload[0]<<8;
		if(tx_len>1U)header|=(uint32_t)payload[1]<<16;
	}
	if(lpm)header|=DSI2_CMD_TX_LP;
	dsi2_write(dsi,DSI2_CRI_TX_HDR,header);
	return dsi2_wait_cri_idle(dsi);
}

static int dsi2_read_response(dw_mipi_dsi2 *dsi, void *rx, size_t rx_len)
{
	uint8_t *payload = rx;
	uint32_t header;
	uint8_t type;
	size_t count;
	int r = dsi2_wait(dsi, DSI2_CORE_STATUS, DSI2_CRI_RD_DATA_AVAIL, DSI2_CRI_RD_DATA_AVAIL,
			  DSI2_CMD_TIMEOUT_US);

	if (r)
		return -r;
	header = dsi2_read(dsi, DSI2_CRI_RX_HDR), type = (uint8_t)(header & 0x3fU);
	switch (type) {
	case MIPI_DSI_RX_ACK_ERROR:
		return -EIO;
	case MIPI_DSI_RX_GENERIC_SHORT_1:
	case MIPI_DSI_RX_DCS_SHORT_1:
		if (!rx_len)
			return 0;
		payload[0] = (uint8_t)(header >> 8);
		return 1;
	case MIPI_DSI_RX_GENERIC_SHORT_2:
	case MIPI_DSI_RX_DCS_SHORT_2:
		count = MIN(rx_len, (size_t)2);
		for (size_t i = 0; i < count; i++)
			payload[i] = (uint8_t)(header >> (8U * (i + 1U)));
		return (int)count;
	case MIPI_DSI_RX_GENERIC_LONG:
	case MIPI_DSI_RX_DCS_LONG: {
		size_t wire_count = (size_t)((header >> 8) & 0xffffU);

		count = MIN(rx_len, wire_count);
		for (size_t offset = 0; offset < wire_count; offset += 4U) {
			uint32_t word = dsi2_read(dsi, DSI2_CRI_RX_PLD);

			for (unsigned int i = 0; i < 4U && offset + i < count; i++)
				payload[offset + i] = (uint8_t)(word >> (i * 8U));
		}
	}
		return (int)count;
	default:
		return -EPROTO;
	}
}

static int dsi2_host_attach(display_mipi_dsi_host*host,unsigned lanes,uint32_t format,uint32_t mode_flags){
	dw_mipi_dsi2*dsi=host?host->private:NULL;
	int r;
	if(unlikely(!dsi||!lanes||lanes>dsi->data.max_data_lanes||!dsi2_format_bpp(format)))RET(EINVAL);
	if(dsi->powered&&(lanes!=dsi->lanes||format!=dsi->format||mode_flags!=dsi->mode_flags))RET(EBUSY);
	if(dsi->attached)return lanes==dsi->lanes&&format==dsi->format&&
		mode_flags==dsi->mode_flags?0:EBUSY;
	if(dsi->data.host_attach&&(r=dsi->data.host_attach(dsi->data.private,lanes,format,mode_flags))!=0)return r;
	dsi->lanes=lanes,dsi->format=format,dsi->mode_flags=mode_flags;
	dsi->attached=true;
	return 0;
}

static void dsi2_host_detach(display_mipi_dsi_host*host){
	dw_mipi_dsi2*dsi=host?host->private:NULL;
	if(!dsi||!dsi->attached)return;
	if(dsi->data.host_detach)dsi->data.host_detach(dsi->data.private);
	dsi->attached=false;
}

static int dsi2_host_transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
			      const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	dw_mipi_dsi2 *dsi = host ? host->private : NULL;
	bool lpm;
	int r;
	if (!dsi || !dsi->powered || channel > 3U || (!tx && tx_len) || (!rx && rx_len) ||
	    tx_len > DSI2_MAX_PACKET || rx_len > DSI2_MAX_PACKET)
		return -EINVAL;
	r = mutex_lock(&dsi->transfer_lock);
	if (r)
		return -r;
	lpm = !!(dsi->mode_flags & MIPI_DSI_MODE_LPM);
	dsi2_update(dsi, DSI2_DSI_VID_TX_CFG, DSI2_LPDT_DISPLAY_CMD_EN,
		    lpm ? DSI2_LPDT_DISPLAY_CMD_EN : 0);
	r = dsi2_write_packet(dsi, channel, type, tx, tx_len, lpm);
	if (r)
		r = -r;
	else if (rx_len)
		r = dsi2_read_response(dsi, rx, rx_len);
	else
		r = (int)tx_len;
	mutex_unlock(&dsi->transfer_lock);
	return r;
}

const display_mipi_dsi_host_ops dsi2_host_ops={
	.attach=dsi2_host_attach,
	.detach=dsi2_host_detach,
	.transfer=dsi2_host_transfer,
};

static int dsi2_timing_property(fdt tree,int node,const char*name,uint32_t*value){
	const fdt32_t*data;
	int length;
	if(!(data=fdt_getprop(tree,node,name,&length))||length<4)return ENOENT;
	*value=fdt32_to_cpu(data[length>=12?1:0]);
	return 0;
}

static int dsi2_parse_timing(fdt tree,int node,display_timing*mode){
	uint32_t clock,hactive,vactive,hfront,hback,hsync;
	uint32_t vfront,vback,vsync,active;
	if(
		dsi2_timing_property(tree,node,"clock-frequency",&clock)||
		dsi2_timing_property(tree,node,"hactive",&hactive)||
		dsi2_timing_property(tree,node,"vactive",&vactive)||
		dsi2_timing_property(tree,node,"hfront-porch",&hfront)||
		dsi2_timing_property(tree,node,"hback-porch",&hback)||
		dsi2_timing_property(tree,node,"hsync-len",&hsync)||
		dsi2_timing_property(tree,node,"vfront-porch",&vfront)||
		dsi2_timing_property(tree,node,"vback-porch",&vback)||
		dsi2_timing_property(tree,node,"vsync-len",&vsync)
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
	if(!dsi2_timing_property(tree,node,"hsync-active",&active)&&active)
		mode->flags|=DISPLAY_TIMING_PHSYNC;
	else mode->flags|=DISPLAY_TIMING_NHSYNC;
	if(!dsi2_timing_property(tree,node,"vsync-active",&active)&&active)
		mode->flags|=DISPLAY_TIMING_PVSYNC;
	else mode->flags|=DISPLAY_TIMING_NVSYNC;
	return 0;
}

static int dsi2_panel_node(dw_mipi_dsi2*dsi,of_node*panel){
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

int dsi2_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	dw_mipi_dsi2*dsi=connector?connector->private:NULL;
	of_node panel;
	fdt tree;
	int timings,node;
	size_t count=0;
	if(unlikely(!dsi||!modes||!capacity))RET(EINVAL);
	if(dsi2_panel_node(dsi,&panel))return 0;
	tree=of_node_get_fdt(&panel);
	if(!tree)return 0;
	timings=fdt_subnode_offset(tree,panel.node,"display-timings");
	if(timings>=0){
		fdt_for_each_subnode(node,tree,timings){
			if(count>=capacity)break;
			if(!dsi2_parse_timing(tree,node,&modes[count]))count++;
		}
	}else{
		node=fdt_subnode_offset(tree,panel.node,"panel-timing");
		if(node>=0&&!dsi2_parse_timing(tree,node,&modes[0]))count=1;
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	if(count)modes[0].flags|=DISPLAY_TIMING_PREFERRED;
	return (int)count;
}

display_connector_status dsi2_detect(display_connector*connector){
	dw_mipi_dsi2*dsi=connector?connector->private:NULL;
	of_node panel;
	if(!dsi)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	return dsi2_panel_node(dsi,&panel)?DISPLAY_CONNECTOR_STATUS_DISCONNECTED:
		DISPLAY_CONNECTOR_STATUS_CONNECTED;
}

int dsi2_mode_valid_one(dw_mipi_dsi2*dsi,const display_timing*mode){
	uint32_t hsa,hbp,vsa,vbp,vfp;
	if(
		!dsi||!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||
		mode->hdisplay>mode->hsync_start||mode->hsync_start>mode->hsync_end||
		mode->hsync_end>mode->htotal||mode->vdisplay>mode->vsync_start||
		mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal||
		!dsi->lanes||!dsi2_format_bpp(dsi->format)
	)RET(EINVAL);
	hsa=mode->hsync_end-mode->hsync_start;
	hbp=mode->htotal-mode->hsync_end;
	vsa=mode->vsync_end-mode->vsync_start;
	vbp=mode->vtotal-mode->vsync_end;
	vfp=mode->vsync_start-mode->vdisplay;
	if(mode->hdisplay>UINT16_MAX||mode->vdisplay>0x3fffU||vsa>0x3ffU||vbp>0x3ffU||vfp>0x3ffU||!hsa||!hbp)RET(ERANGE);
	if(dsi->data.mode_valid)
		return dsi->data.mode_valid(dsi->data.private,mode,dsi->mode_flags,dsi->lanes,dsi->format);
	return 0;
}

static int dsi2_encoder_valid(display_encoder*encoder,const display_timing*mode){
	dw_mipi_dsi2*dsi=encoder?encoder->private:NULL;
	return dsi2_mode_valid_one(dsi,mode);
}

static int dsi2_encoder_enable(display_encoder*encoder,const display_timing*mode){
	(void)mode;
	return encoder&&encoder->private?0:EINVAL;
}

static void dsi2_encoder_disable(display_encoder*encoder){
	(void)encoder;
}

const display_encoder_ops dsi2_encoder_ops={
	.mode_valid=dsi2_encoder_valid,
	.atomic_enable=dsi2_encoder_enable,
	.atomic_disable=dsi2_encoder_disable,
};

uint64_t dsi2_phy_hs_clock(dw_mipi_dsi2*dsi){
	uint64_t rate=(uint64_t)dsi->lane_mbps*1000000U;
	return dsi->iface.phy_type==DW_MIPI_DSI2_CPHY?rate/7U:
		rate/dsi->iface.ppi_width;
}
