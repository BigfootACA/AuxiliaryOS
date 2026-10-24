/* SPDX-License-Identifier: GPL-2.0-only */
/* maXTouch object and message protocol from Linux atmel_mxt_ts.c. */

#include"i2c-touch.h"

typedef struct mxt_touch{
	uint16_t message,command,power,touch;
	uint8_t message_size,report_min,report_max,type;
	uint8_t pressure;
	uint8_t power_config[2];
}mxt_touch;

static uint16_t mxt_le16(const uint8_t*p){return p[0]|((uint16_t)p[1]<<8);}

static int mxt_read(i2c_touch*ts,uint16_t address,void*data,size_t length){
	const uint8_t reg[]={address&255,address>>8};
	return touch_read(ts,reg,sizeof(reg),data,length);
}

static int mxt_write(i2c_touch*ts,uint16_t address,uint8_t value){
	const uint8_t data[]={address&255,address>>8,value};
	return touch_write(ts,data,sizeof(data));
}

static uint32_t mxt_crc(const uint8_t*data,size_t size){
	uint32_t crc=0;
	for(size_t i=0;i<size;i+=2){
		uint16_t word=data[i]|(i+1<size?(uint16_t)data[i+1]<<8:0);
		crc=(crc<<1)^word;
		if(crc&0x1000000U)crc^=0x80001bU;
	}
	return crc&0xffffffU;
}

static int mxt_identify(i2c_touch*ts){
	mxt_touch*chip=ts->chip;
	uint8_t info[7],range[4],cfg;
	uint8_t*table;
	unsigned report=1;
	int r;
	if((r=mxt_read(ts,0,info,sizeof(info)))!=0)return r;
	if(!info[0]||info[0]==255||!info[6])return ENODEV;
	size_t size=7U+6U*info[6];
	if(!(table=malloc(size+3U)))return ENOMEM;
	if((r=mxt_read(ts,0,table,size+3U))!=0)goto out;
	if(mxt_crc(table,size)!=(table[size]|((uint32_t)table[size+1]<<8)|((uint32_t)table[size+2]<<16))){r=ENODEV;goto out;}
	for(unsigned i=0;i<info[6];i++){
		uint8_t*p=table+7+6*i;
		uint16_t address=mxt_le16(p+1);
		unsigned length=p[3]+1U,count=(p[4]+1U)*p[5];
		if(report+count>255U||(uint32_t)address+length*(p[4]+1U)>65536U){r=EPROTO;goto out;}
		switch(p[0]){
			case 5:
				chip->message=address;
				chip->message_size=info[0]==0x80&&info[2]<0x20?length:length-1;
				break;
			case 6:chip->command=address;break;
			case 7:chip->power=address;break;
			case 9:case 100:
				if(chip->type==100)break;
				chip->type=p[0];
				chip->touch=address;
				chip->report_min=report;
				chip->report_max=report+count-1;
				ts->slots=count-(p[0]==100?2:0);
				break;
		}
		report+=count;
	}
	if(!chip->message||!chip->power||!chip->touch||chip->message_size<7||chip->message_size>64||!ts->slots||ts->slots>TOUCH_CONTACTS){r=ENOTSUP;goto out;}
	if(chip->type==100){
		if((r=mxt_read(ts,chip->touch+13,range,2))!=0)goto out;
		if((r=mxt_read(ts,chip->touch+24,range+2,2))!=0)goto out;
		if((r=mxt_read(ts,chip->touch+3,&cfg,1))!=0)goto out;
		if(cfg&2)chip->pressure=6+!!(cfg&1);
		if(chip->pressure>=chip->message_size){r=EPROTO;goto out;}
		if((r=mxt_read(ts,chip->touch+1,&cfg,1))!=0)goto out;
	}else{
		if((r=mxt_read(ts,chip->touch+18,range,4))!=0)goto out;
		if((r=mxt_read(ts,chip->touch+9,&cfg,1))!=0)goto out;
		cfg=(cfg&1)?BIT(5):0;
	}
	ts->prop.max_x=mxt_le16(range)?:1023;
	ts->prop.max_y=mxt_le16(range+2)?:1023;
	if(cfg&BIT(5)){
		uint32_t value=ts->prop.max_x;
		ts->prop.max_x=ts->prop.max_y;
		ts->prop.max_y=value;
	}
	r=mxt_read(ts,chip->power,chip->power_config,2);
	if(!r&&(!chip->power_config[0]||!chip->power_config[1])){
		chip->power_config[0]=100;
		chip->power_config[1]=20;
	}
out:
	free(table);
	return r;
}

static int mxt_start(i2c_touch*ts){
	mxt_touch*chip=ts->chip;
	uint8_t ctrl;
	int r;
	if((r=mxt_write(ts,chip->power,chip->power_config[0]))!=0)return r;
	if((r=mxt_write(ts,chip->power+1,chip->power_config[1]))!=0)return r;
	if((r=mxt_read(ts,chip->touch,&ctrl,1))!=0)return r;
	return mxt_write(ts,chip->touch,ctrl|3);
}

static int mxt_stop(i2c_touch*ts){
	mxt_touch*chip=ts->chip;
	int r=mxt_write(ts,chip->power,0);
	return r?r:mxt_write(ts,chip->power+1,0);
}

static int mxt_messages(i2c_touch*ts){
	mxt_touch*chip=ts->chip;
	uint8_t msg[64];
	int r;
	for(unsigned i=0;i<256;i++){
		if((r=mxt_read(ts,chip->message,msg,chip->message_size))!=0)return r;
		if(msg[0]==255)return 0;
		if(msg[0]<chip->report_min||msg[0]>chip->report_max)continue;
		unsigned slot=msg[0]-chip->report_min;
		if(chip->type==100){
			if(slot<2)continue;
			unsigned type=(msg[1]>>4)&7;
			bool active=(msg[1]&0x80)&&(type==1||type==5);
			touch_contact(ts,slot-2,active,mxt_le16(msg+2),mxt_le16(msg+4),chip->pressure?msg[chip->pressure]:1);
		}else{
			unsigned x=((unsigned)msg[2]<<4)|(msg[4]>>4),y=((unsigned)msg[3]<<4)|(msg[4]&15);
			if(ts->prop.max_x<1024)x>>=2;
			if(ts->prop.max_y<1024)y>>=2;
			touch_contact(ts,slot,(msg[1]&0x80)&&!(msg[1]&0x20),x,y,msg[6]);
		}
	}
	return EOVERFLOW;
}

const touch_protocol touch_mxt={
	.name="Atmel maXTouch",.prefix="atmel",.private_size=sizeof(mxt_touch),
	.identify=mxt_identify,.start=mxt_start,.stop=mxt_stop,.read=mxt_messages,
};

static const touch_protocol mxt_mainline={
	.name="Atmel maXTouch",.private_size=sizeof(mxt_touch),
	.identify=mxt_identify,.start=mxt_start,.stop=mxt_stop,.read=mxt_messages,
};

static of_match mxt_matches[]={
	{"atmel,mxt-ts",&touch_mxt},{"atmel,maxtouch",&mxt_mainline},{NULL,NULL},
};

static driver mxt_driver={
	.id="atmel-mxt",.name="Atmel maXTouch",.type=DRIVER_GENERIC,
	.data_size=sizeof(i2c_touch),.probe=touch_probe,.remove=touch_remove,.of=mxt_matches,
};
REGISTER_DRIVER(mxt_driver);
