/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Silicon Image SII9022 RGB-to-HDMI bridge, adapted to the display core. */

#define TAG "sii9022"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/connections/i2c.h>
#include<kernel/interaction/display/display.h>

#define SII902X_TPI_VIDEO_DATA		0x00U
#define SII902X_TPI_PIXEL_REPETITION	0x08U
#define SII902X_TPI_AVI_INFOFRAME	0x0cU
#define SII902X_SYS_CTRL_DATA		0x1aU
#define SII902X_SYS_CTRL_PWR_DWN	BIT(4)
#define SII902X_SYS_CTRL_OUTPUT_MODE	BIT(0)
#define SII902X_SYS_CTRL_OUTPUT_HDMI	1U
#define SII902X_REG_CHIPID(n)		(0x1bU+(n))
#define SII902X_PWR_STATE_CTRL		0x1eU
#define SII902X_INT_STATUS		0x3dU
#define SII902X_PLUGGED_STATUS		BIT(2)
#define SII902X_REG_TPI_RQB		0xc7U
#define SII902X_MIN_PIXEL_CLOCK_KHZ	25000U
#define SII902X_MAX_PIXEL_CLOCK_KHZ	165000U

typedef struct sii9022 sii9022;

struct sii9022{
	i2c_client*client;
	display_output*output;
	display_bridge bridge;
	mutex lock;
	bool bridge_attached;
};

static int sii9022_read_unlocked(sii9022*chip,uint8_t reg,uint8_t*value){
	if(unlikely(!chip||!chip->client||!value))RET(EINVAL);
	return i2c_smbus_read_byte_data(chip->client,reg,value);
}

static int sii9022_write_unlocked(sii9022*chip,uint8_t reg,uint8_t value){
	if(unlikely(!chip||!chip->client))RET(EINVAL);
	return i2c_smbus_write_byte_data(chip->client,reg,value);
}

static int sii9022_update_unlocked(
	sii9022*chip,uint8_t reg,uint8_t mask,uint8_t value
){
	uint8_t current;
	CHKRET(sii9022_read_unlocked(chip,reg,&current));
	return sii9022_write_unlocked(chip,reg,(current&~mask)|(value&mask));
}

static int sii9022_write_range_unlocked(
	sii9022*chip,uint8_t reg,const uint8_t*values,size_t count
){
	if(unlikely(!values&&count))RET(EINVAL);
	for(size_t i=0;i<count;i++)CHKRET(sii9022_write_unlocked(chip,reg+(uint8_t)i,values[i]));
	return 0;
}

static int sii9022_write_avi_unlocked(sii9022*chip,const display_timing*mode){
	uint8_t frame[17]={0x82,0x02,0x0d};
	unsigned sum=0;
	if(unlikely(!mode))RET(EINVAL);
	frame[5]=(mode->hdisplay*9U==mode->vdisplay*16U)?0x20U:
		(mode->hdisplay*3U==mode->vdisplay*4U)?0x10U:0;
	frame[6]=0x08U;
	for(size_t i=0;i<ARRAY_SIZE(frame);i++)sum+=frame[i];
	frame[3]=(uint8_t)(0U-sum);
	return sii9022_write_range_unlocked(
		chip,SII902X_TPI_AVI_INFOFRAME,frame+3,ARRAY_SIZE(frame)-3U
	);
}

static int sii9022_mode_valid(display_bridge*bridge,const display_timing*mode){
	(void)bridge;
	if(unlikely(!mode||mode->clock_khz<SII902X_MIN_PIXEL_CLOCK_KHZ||
		mode->clock_khz>SII902X_MAX_PIXEL_CLOCK_KHZ))RET(ERANGE);
	return 0;
}

static int sii9022_enable(display_bridge*bridge,const display_timing*mode){
	sii9022*chip=bridge?bridge->private:NULL;
	uint8_t video[10];
	uint32_t clock;
	int r;
	if(unlikely(!chip||!mode))RET(EINVAL);
	clock=(mode->clock_khz+5U)/10U;
	if(clock>UINT16_MAX)RET(EOVERFLOW);
	video[0]=(uint8_t)clock,video[1]=(uint8_t)(clock>>8);
	video[2]=(uint8_t)MIN(
		((uint64_t)mode->clock_khz*1000000ULL)/
		((uint64_t)mode->htotal*mode->vtotal),255U
	);
	video[3]=0;
	video[4]=(uint8_t)mode->hdisplay,video[5]=(uint8_t)(mode->hdisplay>>8);
	video[6]=(uint8_t)mode->vdisplay,video[7]=(uint8_t)(mode->vdisplay>>8);
	video[8]=BIT(6)|BIT(5),video[9]=0;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=sii9022_write_range_unlocked(chip,SII902X_TPI_VIDEO_DATA,video,ARRAY_SIZE(video));
	if(!r)r=sii9022_write_avi_unlocked(chip,mode);
	if(!r)r=sii9022_update_unlocked(
		chip,SII902X_PWR_STATE_CTRL,0x03U,0
	);
	if(!r)r=sii9022_update_unlocked(
		chip,SII902X_SYS_CTRL_DATA,
		SII902X_SYS_CTRL_PWR_DWN|SII902X_SYS_CTRL_OUTPUT_MODE,
		SII902X_SYS_CTRL_OUTPUT_HDMI
	);
	mutex_unlock(&chip->lock);
	return r;
}

static void sii9022_disable(display_bridge*bridge){
	sii9022*chip=bridge?bridge->private:NULL;
	if(!chip||mutex_lock(&chip->lock)!=0)return;
	(void)sii9022_update_unlocked(
		chip,SII902X_SYS_CTRL_DATA,SII902X_SYS_CTRL_PWR_DWN,
		SII902X_SYS_CTRL_PWR_DWN
	);
	mutex_unlock(&chip->lock);
}

static const display_bridge_ops sii9022_bridge_ops={
	.mode_valid=sii9022_mode_valid,
	.atomic_enable=sii9022_enable,
	.atomic_disable=sii9022_disable,
};

static int sii9022_find_output(i2c_client*client,display_output**output){
	of_node endpoint,remote,parent;
	device*remote_dev;
	display_device*display;
	fdt tree;
	if(output)*output=NULL;
	if(unlikely(!client||!output))RET(EINVAL);
	CHKRET(of_graph_get_endpoint_by_id(&client->of_node,0,0,&endpoint));
	CHKRET(of_graph_get_remote_endpoint(&endpoint,&remote));
	CHKRET(of_graph_get_remote_port_parent(&endpoint,&parent));
	if(!(tree=of_node_get_fdt(&parent))||
		!(remote_dev=device_find_by_node(tree,parent.node)))RET(EPROBE_DEFER);
	if(!(display=display_from_device(remote_dev)))RET(EPROBE_DEFER);
	if(!display->dev||!(remote_dev->data)||
		!((display_output*)remote_dev->data)->pipeline)RET(EPROBE_DEFER);
	*output=(display_output*)remote_dev->data;
	return 0;
}

static int sii9022_probe(i2c_client*client,const i2c_device_id*id){
	sii9022*chip;
	display_output*output;
	uint8_t chip_id[4];
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))RET(EINVAL);
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_SMBUS_BYTE_DATA)))
		RET(ENOTSUP);
	if((r=sii9022_find_output(client,&output))!=0)return r;
	if(unlikely(!(chip=zalloc(sizeof(*chip)))))RET(ENOMEM);
	chip->client=client,chip->output=output;
	mutex_init(&chip->lock,"sii9022");
	if((r=sii9022_write_unlocked(chip,SII902X_REG_TPI_RQB,0))!=0)goto fail;
	for(size_t i=0;i<ARRAY_SIZE(chip_id);i++)
		if((r=sii9022_read_unlocked(chip,SII902X_REG_CHIPID(i),&chip_id[i]))!=0)goto fail;
	if(chip_id[0]!=0xb0){
		r=ENODEV;
		goto fail;
	}
	if((r=sii9022_update_unlocked(chip,SII902X_INT_STATUS,0xff,0xff))!=0)goto fail;
	chip->bridge=(display_bridge){
		.dev=client->adapter->dev,
		.name="sii9022",
		.ops=&sii9022_bridge_ops,
		.private=chip,
	};
	if((r=display_bridge_attach_output(output,&chip->bridge))!=0)goto fail;
	chip->bridge_attached=true;
	client->data=chip;
	dev_info(client->adapter->dev,"SII9022 HDMI bridge at 0x%02x",client->addr);
	return 0;
fail:
	free(chip);
	return r;
}

static int sii9022_remove(i2c_client*client){
	sii9022*chip=client?client->data:NULL;
	int r;
	if(!chip)return 0;
	if(chip->bridge_attached&&(r=display_bridge_detach_output(chip->output,&chip->bridge))!=0)
		return r;
	client->data=NULL;
	free(chip);
	return 0;
}

static const of_match sii9022_of_matches[]={
	{"sil,sii9022",NULL},
	{"sil,sii9022-cpi",NULL},
	{"sil,sii9022-tpi",NULL},
	{NULL,NULL},
};

static const i2c_device_id sii9022_ids[]={
	{"sii9022",0},
	{{0},0},
};

static i2c_driver sii9022_driver={
	.name="sii9022",
	.id_table=sii9022_ids,
	.of_match_table=sii9022_of_matches,
	.probe=sii9022_probe,
	.remove=sii9022_remove,
};

static void sii9022_init(void){
	int r=i2c_register_driver(&sii9022_driver);
	if(r&&r!=EEXIST)log_warn("SII9022 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(sii9022_init);
