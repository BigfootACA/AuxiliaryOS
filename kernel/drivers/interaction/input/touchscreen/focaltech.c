/* SPDX-License-Identifier: GPL-2.0-only */
/* Register protocol from Linux edt-ft5x06 and the downstream FT87xx driver. */

#include"i2c-touch.h"

static int focal_identify(i2c_touch*ts){
	uint8_t high,low;
	int r;
	if((r=touch_read8(ts,0xa3,&high,1))!=0)return r;
	if(ts->protocol==&touch_ft5x46||of_is_compatible(&ts->dev->of,"focaltech,ft8716")){
		if(high!=0x87&&high!=0x54)return ENODEV;
	}else{
		if((r=touch_read8(ts,0x9f,&low,1))!=0)return r;
		if(!((high==0x87&&low==0x19)||(high==0x54&&low==0x52)))return ENODEV;
	}
	ts->slots=10;
	uint32_t slots;
	if(!of_read_u32(&ts->dev->of,"focaltech,max-touch-number",&slots))ts->slots=slots;
	return 0;
}

static int focal_start(i2c_touch*ts){
	return touch_write8(ts,0xa4,1);
}

static int focal_stop(i2c_touch*ts){
	return touch_write8(ts,0xa5,3);
}

static int focal_read(i2c_touch*ts){
	uint8_t data[3+6*TOUCH_CONTACTS];
	bool seen[TOUCH_CONTACTS]={false};
	unsigned active=0;
	int r;
	if((r=touch_read8(ts,0,data,3+6*ts->slots))!=0)return r;
	if((data[0]&0x70)||(data[2]&0x0f)>ts->slots)return EPROTO;
	for(unsigned i=0;i<ts->slots;i++){
		uint8_t*p=data+3+6*i;
		unsigned slot=p[2]>>4,event=p[0]>>6;
		if(slot==15)break;
		if(slot>=ts->slots||seen[slot]||event==3)return EPROTO;
		seen[slot]=true;
		if(event!=1)active++;
	}
	if(active!=(data[2]&15))return EPROTO;
	memzero(ts->contacts,sizeof(ts->contacts));
	for(unsigned i=0;i<ts->slots;i++){
		uint8_t*p=data+3+6*i;
		unsigned slot=p[2]>>4;
		if(slot==15)break;
		touch_contact(ts,slot,(p[0]>>6)!=1,((p[0]&15)<<8)|p[1],((p[2]&15)<<8)|p[3],p[4]?:1);
	}
	return 0;
}

const touch_protocol touch_focal={
	.name="FocalTech touchscreen",.prefix="focaltech",
	.identify=focal_identify,.start=focal_start,.stop=focal_stop,.read=focal_read,
};

const touch_protocol touch_ft5x46={
	.name="FocalTech FT5x46 touchscreen",.prefix="ft5x46_i2c",
	.identify=focal_identify,.start=focal_start,.stop=focal_stop,.read=focal_read,
};

static const touch_protocol focal_mainline={
	.name="FocalTech touchscreen",
	.identify=focal_identify,.start=focal_start,.stop=focal_stop,.read=focal_read,
};

static of_match focal_matches[]={
	{"focaltech,focal",&touch_focal},
	/* Downstream FocalTech V3 nodes; a second panel's controller adds "_sec". */
	{"focaltech,fts_ts",&touch_focal},
	{"focaltech,fts_ts_sec",&touch_focal},
	{"ft,ft5x46_i2c",&touch_ft5x46},
	{"focaltech,ft5452",&focal_mainline},
	{"focaltech,ft8716",&focal_mainline},
	{"focaltech,ft8719",&focal_mainline},
	{NULL,NULL},
};

extern const struct driver_acpi_ops focaltech_acpi;
static driver focal_driver={
	.id="focaltech-touch",.name="FocalTech I2C touchscreen",.type=DRIVER_GENERIC,
	.data_size=sizeof(i2c_touch),.probe=touch_probe,.remove=touch_remove,.of=focal_matches,
	.acpi=&focaltech_acpi,
};
REGISTER_DRIVER(focal_driver);
