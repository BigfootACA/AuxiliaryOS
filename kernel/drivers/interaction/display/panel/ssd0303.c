/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Solomon SSD0303 I2C monochrome display, adapted from the SSD130x protocol. */

#define TAG "ssd0303"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/connections/i2c.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/area.h>
#include<kernel/video/screen.h>

#define SSD0303_COMMAND 0x00U
#define SSD0303_DATA 0x40U
#define SSD0303_DISPLAY_OFF 0xaeU
#define SSD0303_DISPLAY_ON 0xafU
#define SSD0303_SET_START_LINE 0x40U
#define SSD0303_SET_CONTRAST 0x81U
#define SSD0303_SET_ADDRESS_MODE 0x20U
#define SSD0303_ADDRESS_MODE_PAGE 0x02U
#define SSD0303_SET_MULTIPLEX 0xa8U
#define SSD0303_SET_DISPLAY_OFFSET 0xd3U
#define SSD0303_SET_CLOCK 0xd5U
#define SSD0303_SET_CHARGE_PUMP 0x8dU
#define SSD0303_SET_PRECHARGE 0xd9U
#define SSD0303_SET_COM_PINS 0xdaU
#define SSD0303_SET_VCOMH 0xdbU
#define SSD0303_SEGMENT_REMAP 0xa1U
#define SSD0303_COM_SCAN_REVERSE 0xc8U
#define SSD0303_NORMAL_DISPLAY 0xa6U
#define SSD0303_PAGE_START 0xb0U
#define SSD0303_COLUMN_LOW 0x00U
#define SSD0303_COLUMN_HIGH 0x10U

typedef struct ssd0303 ssd0303;
typedef struct ssd0303_display ssd0303_display;

struct ssd0303{
	i2c_client*client;
	device*display_dev;
	size_t width;
	size_t height;
	void*buffer;
	size_t buffer_length;
};

struct ssd0303_display{
	display_device display;
	ssd0303*panel;
	display_mode mode;
};

static int ssd0303_write(ssd0303*panel,uint8_t control,const void*data,size_t length){
	i2c_msg message;
	uint8_t*packet;
	int done=0,r;
	if(unlikely(!panel||!panel->client||(!data&&length)))RET(EINVAL);
	if(unlikely(length>=UINT16_MAX))RET(EOVERFLOW);
	if(unlikely(!(packet=malloc(length+1))))RET(ENOMEM);
	packet[0]=control;
	if(length)memcpy(packet+1,data,length);
	message=(i2c_msg){
		.addr=panel->client->addr,
		.flags=panel->client->flags&I2C_M_TEN,
		.len=(uint16_t)(length+1),
		.buf=packet,
	};
	r=i2c_transfer(panel->client->adapter,&message,1,&done);
	free(packet);
	if(r)return r;
	return done==1?0:EIO;
}

static int ssd0303_command(ssd0303*panel,const uint8_t*commands,size_t length){
	return ssd0303_write(panel,SSD0303_COMMAND,commands,length);
}

static int ssd0303_data(ssd0303*panel,const uint8_t*data,size_t length){
	return ssd0303_write(panel,SSD0303_DATA,data,length);
}

static int ssd0303_init_controller(ssd0303*panel){
	uint8_t commands[]={
		SSD0303_DISPLAY_OFF,
		SSD0303_SET_CLOCK,0x80,
		SSD0303_SET_MULTIPLEX,(uint8_t)(panel->height-1U),
		SSD0303_SET_DISPLAY_OFFSET,0x00,
		SSD0303_SET_START_LINE,
		SSD0303_SET_CHARGE_PUMP,0x14,
		SSD0303_SET_ADDRESS_MODE,SSD0303_ADDRESS_MODE_PAGE,
		SSD0303_SEGMENT_REMAP,
		SSD0303_COM_SCAN_REVERSE,
		SSD0303_SET_COM_PINS,0x12,
		SSD0303_SET_CONTRAST,0x7f,
		SSD0303_SET_PRECHARGE,0xf1,
		SSD0303_SET_VCOMH,0x40,
		SSD0303_NORMAL_DISPLAY,
	};
	int r=ssd0303_command(panel,commands,ARRAY_SIZE(commands));
	if(r)return r;
	return ssd0303_command(panel,(uint8_t[]){SSD0303_DISPLAY_ON},1);
}

static bool ssd0303_pixel_on(const uint8_t*pixel){
	uint32_t luminance;
	if(!pixel)return false;
	luminance=(uint32_t)pixel[0]*77U+(uint32_t)pixel[1]*150U+
		(uint32_t)pixel[2]*29U;
	return luminance>=UINT32_C(128)*256U;
}

static int ssd0303_flush(device*dev,const area*dirty){
	ssd0303_display*display=dev?dev->data:NULL;
	screen*screen;
	area clipped;
	size_t first_page,last_page,first_column,last_column,column_count;
	uint8_t*packet;
	if(unlikely(!display||!(display->panel)||!dirty))RET(EINVAL);
	screen=&display->display.screen;
	if(unlikely(screen->format!=FORMAT_RGB888||screen->stride<screen->width*3U))RET(EINVAL);
	clipped=*dirty;
	area_fix(&clipped);
	clipped.s.x=MIN(clipped.s.x,screen->width);
	clipped.s.y=MIN(clipped.s.y,screen->height);
	clipped.d.x=MIN(clipped.d.x,screen->width);
	clipped.d.y=MIN(clipped.d.y,screen->height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))return 0;
	first_column=clipped.s.x;
	last_column=clipped.d.x;
	first_page=clipped.s.y/8U;
	last_page=(clipped.d.y+7U)/8U;
	column_count=last_column-first_column;
	if(unlikely(column_count>SIZE_MAX-1U))RET(EOVERFLOW);
	if(unlikely(!(packet=malloc(column_count+1U))))RET(ENOMEM);
	for(size_t page=first_page;page<last_page;page++){
		uint8_t commands[]={
			(uint8_t)(SSD0303_PAGE_START+(page&7U)),
			(uint8_t)(SSD0303_COLUMN_LOW|(first_column&0x0fU)),
			(uint8_t)(SSD0303_COLUMN_HIGH|((first_column>>4)&0x0fU)),
		};
		int r=ssd0303_command(display->panel,commands,ARRAY_SIZE(commands));
		if(r){
			free(packet);
			return r;
		}
		packet[0]=SSD0303_DATA;
		for(size_t x=first_column;x<last_column;x++){
			uint8_t value=0;
			for(size_t bit=0;bit<8;bit++){
				size_t y=page*8U+bit;
				const uint8_t*pixel;
				if(y>=screen->height)break;
				pixel=(const uint8_t*)screen->buffer+y*screen->stride+x*3U;
				if(ssd0303_pixel_on(pixel))value|=BIT(bit);
			}
			packet[1+x-first_column]=value;
		}
		if((r=ssd0303_data(display->panel,packet+1,column_count))!=0){
			free(packet);
			return r;
		}
	}
	free(packet);
	return 0;
}

static int ssd0303_set_mode(device*dev,const display_mode*mode){
	ssd0303_display*display=dev?dev->data:NULL;
	if(unlikely(!display||!display->panel||!mode))RET(EINVAL);
	if(mode->id!=display->mode.id||mode->width!=display->mode.width||
		mode->height!=display->mode.height||mode->stride!=display->mode.stride||
		mode->format!=display->mode.format)RET(ENOTSUP);
	return 0;
}

static int ssd0303_display_probe(device*dev){
	ssd0303_display*display=dev?dev->data:NULL;
	ssd0303*panel;
	uint32_t width=128,height=64;
	size_t stride,required;
	int r;
	if(unlikely(!display||!(panel=display->panel)||!panel->client))RET(EINVAL);
	if(of_read_u32(&panel->client->of_node,"solomon,width",&width)!=0)width=128;
	if(of_read_u32(&panel->client->of_node,"solomon,height",&height)!=0)height=64;
	if(unlikely(!width||width>256U||height<8U||height>128U||(height&7U)))RET(EINVAL);
	if(unlikely((size_t)width>SIZE_MAX/3U))RET(EOVERFLOW);
	stride=(size_t)width*3U;
	if(unlikely((size_t)height>SIZE_MAX/stride))RET(EOVERFLOW);
	required=(size_t)height*stride;
	if(unlikely(!(panel->buffer=calloc(1,required))))RET(ENOMEM);
	panel->width=width,panel->height=height,panel->buffer_length=required;
	display->mode=(display_mode){
		.id=0,
		.refresh_millihz=60000,
		.width=width,
		.height=height,
		.stride=stride,
		.buffer_length=required,
		.format=FORMAT_RGB888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_device_init(&display->display,dev,panel->buffer,required,
		&display->mode,1,0))!=0)goto fail_buffer;
	if((r=ssd0303_init_controller(panel))!=0)goto fail_display;
	if((r=screen_clear(&display->display.screen))!=0)goto fail_display;
	if((r=display_refresh(dev))!=0)goto fail_display;
	dev_info(dev,"SSD0303 I2C display %zux%zu",display->mode.width,display->mode.height);
	return 0;
fail_display:
	{
		int cleanup=display_device_unregister(&display->display);
		if(cleanup)return cleanup;
	}
fail_buffer:
	free(panel->buffer);
	panel->buffer=NULL,panel->buffer_length=0;
	return r;
}

static int ssd0303_display_remove(device*dev){
	ssd0303_display*display=dev?dev->data:NULL;
	ssd0303*panel=display?display->panel:NULL;
	int r;
	if(!display)return 0;
	if(display->display.registered&&(r=display_device_unregister(&display->display))!=0)return r;
	if(panel){
		free(panel->buffer);
		panel->buffer=NULL,panel->buffer_length=0;
		panel->display_dev=NULL;
	}
	return 0;
}

static const display_ops ssd0303_display_ops={
	.set_mode=ssd0303_set_mode,
	.flush=ssd0303_flush,
};

static display_driver ssd0303_display_driver={
	.driver={
		.id="ssd0303-display",
		.name="Solomon SSD0303 display",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(ssd0303_display),
		.probe=ssd0303_display_probe,
		.remove=ssd0303_display_remove,
	},
	.ops=&ssd0303_display_ops,
};

REGISTER_DRIVER(ssd0303_display_driver);

static const of_match ssd0303_of_matches[]={
	{"solomon,ssd0303",NULL},
	{"qemu,ssd0303",NULL},
	{NULL,NULL},
};

static const i2c_device_id ssd0303_ids[]={
	{"ssd0303",0},
	{{0},0},
};

static int ssd0303_probe(i2c_client*client,const i2c_device_id*id){
	ssd0303*panel;
	device*dev;
	ssd0303_display*display;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))RET(EINVAL);
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))RET(ENOTSUP);
	if(unlikely(!(panel=zalloc(sizeof(*panel)))))RET(ENOMEM);
	panel->client=client;
	if(unlikely(!(dev=device_create_by_driver(&ssd0303_display_driver.driver)))){
		r=errno?:ENOMEM;
		goto fail_panel;
	}
	display=dev->data;
	display->panel=panel;
	panel->display_dev=dev;
	if(client->of_node.fdt)dev->of=client->of_node;
	snprintf(dev->id,sizeof(dev->id),"ssd0303-%02x",client->addr);
	if((r=device_register(drv_system,dev))!=0)goto fail_device;
	if((r=driver_call_probe(dev))!=0){
		int cleanup=device_unregister(dev);
		if(cleanup)return cleanup;
		goto fail_device_data;
	}
	client->data=panel;
	return 0;
fail_device:
	free(dev->data);
fail_device_data:
	free(dev);
fail_panel:
	free(panel);
	return r;
}

static int ssd0303_remove(i2c_client*client){
	ssd0303*panel=client?client->data:NULL;
	device*display_dev;
	int r;
	if(!panel)return 0;
	display_dev=panel->display_dev;
	if(display_dev&&(r=device_unregister(display_dev))!=0)return r;
	if(display_dev){
		free(display_dev->data);
		free(display_dev);
	}
	client->data=NULL;
	free(panel);
	return 0;
}

static i2c_driver ssd0303_driver={
	.name="ssd0303",
	.id_table=ssd0303_ids,
	.of_match_table=ssd0303_of_matches,
	.probe=ssd0303_probe,
	.remove=ssd0303_remove,
};

static void ssd0303_init(void){
	int r=i2c_register_driver(&ssd0303_driver);
	if(r&&r!=EEXIST)log_warn("SSD0303 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(ssd0303_init);
