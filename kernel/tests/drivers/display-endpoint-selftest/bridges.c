/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include"display-endpoint-fixture.h"
#include<stdlib.h>
#include<stdio.h>
#include<kernel/connections/i2c.h>
#include<kernel/soc/phy.h>
#include<kernel/interaction/display/display-edid.h>
#include"../../../drivers/interaction/display/bridge/analogix-dp-bridge/analogix-dp-internal.h"
#include"../../../drivers/interaction/display/bridge/dw-dp-bridge/dw-dp-internal.h"
#include"../../../drivers/interaction/display/bridge/dw-hdmi-qp-bridge/dw-hdmi-qp-internal.h"

/* hdmi-4k-300mhz EDID produced by v4l2-ctl, as used by mainline hdmirx. */
static const uint8_t real_edid[2*DISPLAY_EDID_BLOCK_SIZE]={
	0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00,
	0x31,0xd8,0x34,0x12,0x00,0x00,0x00,0x00,
	0x22,0x1a,0x01,0x03,0x80,0x60,0x36,0x78,
	0x0f,0xee,0x91,0xa3,0x54,0x4c,0x99,0x26,
	0x0f,0x50,0x54,0x2f,0xcf,0x00,0x31,0x59,
	0x45,0x59,0x81,0x80,0x81,0x40,0x90,0x40,
	0x95,0x00,0xa9,0x40,0xb3,0x00,0x04,0x74,
	0x00,0x30,0xf2,0x70,0x5a,0x80,0xb0,0x58,
	0x8a,0x00,0xc0,0x1c,0x32,0x00,0x00,0x1e,
	0x00,0x00,0x00,0xfd,0x00,0x18,0x55,0x18,
	0x87,0x1e,0x00,0x0a,0x20,0x20,0x20,0x20,
	0x20,0x20,0x00,0x00,0x00,0xfc,0x00,0x68,
	0x64,0x6d,0x69,0x2d,0x34,0x6b,0x2d,0x33,
	0x30,0x30,0x0a,0x20,0x00,0x00,0x00,0x10,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x01,0xc5,
	0x02,0x03,0x40,0xf1,0x4f,0x5f,0x5e,0x5d,
	0x10,0x1f,0x04,0x13,0x22,0x21,0x20,0x05,
	0x14,0x02,0x11,0x01,0x23,0x09,0x07,0x07,
	0x83,0x01,0x00,0x00,0x6d,0x03,0x0c,0x00,
	0x10,0x00,0x00,0x3c,0x21,0x00,0x60,0x01,
	0x02,0x03,0x67,0xd8,0x5d,0xc4,0x01,0x00,
	0x00,0x00,0xe2,0x00,0xca,0xe3,0x05,0x00,
	0x00,0xe3,0x06,0x01,0x00,0xe2,0x0d,0x5f,
	0xa3,0x66,0x00,0xa0,0xf0,0x70,0x1f,0x80,
	0x30,0x20,0x35,0x00,0xc0,0x1c,0x32,0x00,
	0x00,0x1e,0x1a,0x36,0x80,0xa0,0x70,0x38,
	0x1f,0x40,0x30,0x20,0x35,0x00,0xc0,0x1c,
	0x32,0x00,0x00,0x1a,0x1a,0x1d,0x00,0x80,
	0x51,0xd0,0x1c,0x20,0x40,0x80,0x35,0x00,
	0xc0,0x1c,0x32,0x00,0x00,0x1c,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa1,
};

static void bridge_edid_checksum(uint8_t*block){
	uint8_t sum=0;
	block[DISPLAY_EDID_BLOCK_SIZE-1]=0;
	for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)sum+=block[i];
	block[DISPLAY_EDID_BLOCK_SIZE-1]=(uint8_t)-sum;
}

static void bridge_make_tv_edid(uint8_t edid[2*DISPLAY_EDID_BLOCK_SIZE],bool television){
	uint8_t*extension=edid+DISPLAY_EDID_BLOCK_SIZE;
	memcpy(edid,real_edid,sizeof(real_edid));
	memset(extension,0,DISPLAY_EDID_BLOCK_SIZE);
	extension[0]=0x70;
	extension[1]=0x20;
	extension[2]=0;
	extension[3]=television?3:4;
	extension[4]=0;
	extension[5]=(uint8_t)-(extension[1]+extension[3]);
	bridge_edid_checksum(extension);
}

typedef struct bridge_edid_bus{
	const uint8_t*data;
	size_t size;
	uint8_t segment;
	uint8_t offset;
}bridge_edid_bus;

typedef struct bridge_edid_fixture{
	device dev;
	uint32_t registers[0x800U/4U];
	phy lane;
	phy* lanes[1];
	phy_provider provider;
	bridge_edid_bus bus;
}bridge_edid_fixture;

static int bridge_phy_power(phy*lane){
	(void)lane;
	return 0;
}

static int bridge_phy_configure(phy*lane,const void*options){
	(void)lane;
	(void)options;
	return 0;
}

static const phy_ops bridge_phy_ops={
	.power_on=bridge_phy_power,
	.power_off_checked=bridge_phy_power,
	.configure=bridge_phy_configure,
};

static bool bridge_fixture_init(bridge_edid_fixture*fixture){
	memzero(fixture,sizeof(*fixture));
	fixture->dev.status=DEVICE_STARTED;
	fixture->lane.ops=&bridge_phy_ops;
	fixture->lanes[0]=&fixture->lane;
	fixture->provider=(phy_provider){
		.dev=&fixture->dev,
		.phys=fixture->lanes,
		.count=1,
	};
	fixture->bus=(bridge_edid_bus){
		.data=real_edid,
		.size=sizeof(real_edid),
	};
	return !phy_provider_register(&fixture->provider);
}

static int bridge_aux_transfer(
	display_dp_aux*aux,uint8_t request,uint32_t address,
	void*buffer,size_t size
){
	bridge_edid_bus*bus=aux->private;
	uint8_t*bytes=buffer;
	size_t at;
	if((request&DISPLAY_DP_AUX_I2C_READ)&&address==0x50U){
		at=(size_t)bus->segment*256U+bus->offset;
		if(at+size>bus->size)return -EIO;
		memcpy(bytes,bus->data+at,size);
		bus->offset+=(uint8_t)size;
		return (int)size;
	}
	if(!(request&DISPLAY_DP_AUX_I2C_READ)&&size==1U){
		if(address==0x30U)bus->segment=bytes[0];
		else if(address==0x50U)bus->offset=bytes[0];
		else return -EIO;
		return 1;
	}
	return -EIO;
}

static const display_dp_aux_ops bridge_aux_ops={
	.transfer=bridge_aux_transfer,
};

static int bridge_i2c_transfer(
	i2c_adapter*adapter,i2c_msg*messages,int count,int*done
){
	bridge_edid_bus*bus=adapter->algo_data;
	for(int i=0;i<count;i++){
		i2c_msg*message=&messages[i];
		size_t at;
		if(message->addr==0x30U){
			bus->segment=message->buf[0];
		}else if(message->addr==0x50U&&(message->flags&I2C_M_RD)){
			at=(size_t)bus->segment*256U+bus->offset;
			if(at+message->len>bus->size)return EIO;
			memcpy(message->buf,bus->data+at,message->len);
			bus->offset+=(uint8_t)message->len;
		}else if(message->addr==0x50U&&message->len){
			bus->offset=message->buf[0];
		}else return ENXIO;
	}
	*done=count;
	return 0;
}

static uint32_t bridge_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

static const i2c_algorithm bridge_i2c_algorithm={
	.master_xfer=bridge_i2c_transfer,
	.functionality=bridge_i2c_functionality,
};

static bool bridge_has_mode(
	const display_timing*modes,size_t count,uint32_t clock,
	uint32_t width,uint32_t height
){
	for(size_t i=0;i<count;i++)if(
		modes[i].clock_khz==clock&&modes[i].hdisplay==width&&
		modes[i].vdisplay==height
	)return true;
	return false;
}

static void bridge_check_modes(
	const display_timing*modes,size_t count,const char*name
){
	char description[160];
	bool base=count&&modes[0].id==0&&
		modes[0].clock_khz==297000U&&modes[0].hdisplay==3840U&&
		modes[0].vdisplay==2160U&&modes[0].hsync_start==4016U&&
		modes[0].hsync_end==4104U&&modes[0].htotal==4400U&&
		modes[0].vsync_start==2168U&&modes[0].vsync_end==2178U&&
		modes[0].vtotal==2250U&&
		(modes[0].flags&DISPLAY_TIMING_PREFERRED);
	snprintf(
		description,sizeof(description),
		"%s reads the base DTD as its preferred mode",name
	);
	display_endpoint_test_check(base,description);
	snprintf(
		description,sizeof(description),
		"%s reads the CTA VIC 16 timing",name
	);
	display_endpoint_test_check(
		bridge_has_mode(modes,count,148500U,1920U,1080U),description
	);
	snprintf(
		description,sizeof(description),
		"%s merges the base DTD and CTA extension without duplicates",name
	);
	display_endpoint_test_check(count==18,description);
}

static void bridge_check_television(
	bridge_edid_fixture*fixture,
	int(*get_modes)(display_connector*,display_timing*,size_t),
	display_connector*connector,display_timing*modes,const char*name
){
	uint8_t tv_edid[2*DISPLAY_EDID_BLOCK_SIZE];
	char description[160];
	int r;
	bridge_make_tv_edid(tv_edid,true);
	fixture->bus.data=tv_edid;
	fixture->bus.size=sizeof(tv_edid);
	fixture->bus.segment=fixture->bus.offset=0;
	memzero(modes,32*sizeof(*modes));
	connector->tv_sink=false;
	r=get_modes(connector,modes,32);
	snprintf(description,sizeof(description),
		"%s reads a DisplayID TV declaration from EDID",name);
	display_endpoint_test_check(r>0&&connector->tv_sink,description);
	fixture->bus.data=real_edid;
	fixture->bus.size=sizeof(real_edid);
	fixture->bus.segment=fixture->bus.offset=0;
}

static void bridge_test_analogix(bridge_edid_fixture*fixture){
	analogix_dp dp={
		.data={
			.max_link_rate_khz=540000U,
			.max_lanes=4,
			.dp_phy=&fixture->lane,
			.private=&fixture->bus,
		},
		.base=(uint8_t*)fixture->registers,
		.register_length=sizeof(fixture->registers),
	};
	display_connector connector={.private=&dp};
	display_timing modes[32]={0};
	int r;
	dp.aux=(display_dp_aux){
		.dev=&fixture->dev,
		.name="analogix-edid-test",
		.ops=&bridge_aux_ops,
		.private=&fixture->bus,
	};
	dp.link_probed=true;
	fixture->registers[AX_DEBUG_CTL/4U]=AX_PLL_LOCK;
	fixture->bus.segment=fixture->bus.offset=0;
	if(!display_endpoint_test_check(
		!display_dp_aux_register(&dp.aux),
		"register the Analogix EDID test bus"
	))return;
	r=ax_connector_ops.get_modes(&connector,modes,ARRAY_SIZE(modes));
	bridge_check_modes(modes,r>0?(size_t)r:0,"Analogix-DP");
	bridge_check_television(fixture,ax_connector_ops.get_modes,&connector,modes,"Analogix-DP");
	display_endpoint_test_check(
		!display_dp_aux_unregister(&dp.aux)&&!fixture->lane.power_count,
		"release the Analogix EDID test bus and PHY power"
	);
}

static void bridge_test_dw_dp(bridge_edid_fixture*fixture){
	dw_dp dp={
		.data={
			.max_link_rate_khz=540000U,
			.max_lanes=4,
			.dp_phy=&fixture->lane,
			.private=&fixture->bus,
		},
	};
	display_connector connector={.private=&dp};
	display_timing modes[32]={0};
	int r;
	dp.aux=(display_dp_aux){
		.dev=&fixture->dev,
		.name="dw-dp-edid-test",
		.ops=&bridge_aux_ops,
		.private=&fixture->bus,
	};
	dp.link_probed=true;
	fixture->bus.segment=fixture->bus.offset=0;
	if(!display_endpoint_test_check(
		!display_dp_aux_register(&dp.aux),
		"register the DW-DP EDID test bus"
	))return;
	r=dw_dp_connector_ops.get_modes(&connector,modes,ARRAY_SIZE(modes));
	bridge_check_modes(modes,r>0?(size_t)r:0,"DW-DP");
	bridge_check_television(fixture,dw_dp_connector_ops.get_modes,&connector,modes,"DW-DP");
	display_endpoint_test_check(
		!display_dp_aux_unregister(&dp.aux)&&!fixture->lane.power_count,
		"release the DW-DP EDID test bus and PHY power"
	);
}

static void bridge_test_dw_hdmi_qp(bridge_edid_fixture*fixture){
	dw_hdmi_qp hdmi={
		.data={.no_hpd=true},
		.ddc={
			.name="dw-hdmi-qp-edid-test",
			.nr=-1,
			.algo=&bridge_i2c_algorithm,
			.algo_data=&fixture->bus,
			.retries=0,
			.timeout_ms=100,
		},
	};
	display_connector connector={.private=&hdmi};
	display_timing modes[32]={0};
	int r;
	fixture->bus.segment=fixture->bus.offset=0;
	if(!display_endpoint_test_check(
		!i2c_add_adapter(&hdmi.ddc),
		"register the DW-HDMI-QP DDC test bus"
	))return;
	r=qp_get_modes(&connector,modes,ARRAY_SIZE(modes));
	bridge_check_modes(modes,r>0?(size_t)r:0,"DW-HDMI-QP");
	bridge_check_television(fixture,qp_get_modes,&connector,modes,"DW-HDMI-QP");
	display_endpoint_test_check(
		!i2c_del_adapter(&hdmi.ddc),
		"release the DW-HDMI-QP DDC test bus"
	);
}

void display_endpoint_test_bridge_edid(void){
	bridge_edid_fixture*fixture=malloc(sizeof(*fixture));
	if(!display_endpoint_test_check(fixture!=NULL,"allocate the bridge EDID fixture"))return;
	if(!display_endpoint_test_check(
		bridge_fixture_init(fixture),
		"register the bridge EDID test PHY"
	))goto out;
	bridge_test_analogix(fixture);
	bridge_test_dw_dp(fixture);
	bridge_test_dw_hdmi_qp(fixture);
	display_endpoint_test_check(
		!phy_provider_unregister(&fixture->provider),
		"release the bridge EDID test PHY"
	);
out:
	free(fixture);
}
