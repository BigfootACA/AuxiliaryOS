/* SPDX-License-Identifier: GPL-2.0-only */
/* RMI4 PDT and F12 discovery from Linux rmi4 and the downstream DSX driver. */

#include"i2c-touch.h"

typedef struct rmi_function{
	uint16_t query,control,data;
}rmi_function;

typedef struct rmi_touch{
	rmi_function f01,f12;
	uint8_t interrupts[8];
	unsigned irq_count;
	uint16_t report;
	uint16_t objects;
}rmi_touch;

static int rmi_read(i2c_touch*ts,uint16_t address,void*data,size_t size){
	int r=touch_write8(ts,255,address>>8);
	return r?r:touch_read8(ts,address&255,data,size);
}

static int rmi_write(i2c_touch*ts,uint16_t address,uint8_t value){
	int r=touch_write8(ts,255,address>>8);
	return r?r:touch_write8(ts,address&255,value);
}

static bool rmi_present(const uint8_t*query,unsigned reg){
	return !!(query[1+reg/8]&BIT(reg%8));
}

static unsigned rmi_offset(const uint8_t*query,unsigned reg){
	unsigned offset=0;
	for(unsigned i=0;i<reg;i++)offset+=rmi_present(query,i);
	return offset;
}

static int rmi_identify(i2c_touch*ts){
	rmi_touch*chip=ts->chip;
	uint8_t pdt[6],id,query[9]={0},size,ctrl[4];
	unsigned irq=0;
	int r;
	for(unsigned page=0;page<4;page++){
		for(int at=0xe9;at>=5;at-=6){
			if((r=rmi_read(ts,(page<<8)|at,pdt,sizeof(pdt)))!=0)return r;
			if(!pdt[5]||pdt[5]==255)break;
			unsigned sources=pdt[4]&7;
			if(irq+sources>64)return EOVERFLOW;
			rmi_function fn={.query=(page<<8)|pdt[0],.control=(page<<8)|pdt[2],.data=(page<<8)|pdt[3]};
			if(pdt[5]==1)chip->f01=fn;
			if(pdt[5]==0x12)chip->f12=fn;
			if(pdt[5]==1||pdt[5]==0x12)
				for(unsigned i=irq;i<irq+sources;i++)chip->interrupts[i/8]|=BIT(i%8);
			irq+=sources;
		}
	}
	if(!chip->f01.query)return ENODEV;
	if((r=rmi_read(ts,chip->f01.query,&id,1))!=0)return r;
	if(id!=1)return ENODEV;
	if(!chip->f12.query||!irq)return ENOTSUP;
	chip->irq_count=(irq+7)/8;
	if((r=rmi_read(ts,chip->f12.query+4,&size,1))!=0)return r;
	if(size<5)return ENOTSUP;
	if((r=rmi_read(ts,chip->f12.query+5,query,MIN(size,sizeof(query))))!=0)return r;
	if(!rmi_present(query,8)||!rmi_present(query,23)||!rmi_present(query,28))return ENOTSUP;
	if((r=rmi_read(ts,chip->f12.control+rmi_offset(query,8),ctrl,4))!=0)return r;
	ts->prop.max_x=ctrl[0]|((uint16_t)ctrl[1]<<8);
	ts->prop.max_y=ctrl[2]|((uint16_t)ctrl[3]<<8);
	if((r=rmi_read(ts,chip->f12.control+rmi_offset(query,23),ctrl,2))!=0)return r;
	ts->slots=ctrl[1];
	chip->report=chip->f12.control+rmi_offset(query,28);
	if((r=rmi_read(ts,chip->f12.query+7,&size,1))!=0)return r;
	if(size<2)return ENOTSUP;
	if((r=rmi_read(ts,chip->f12.query+8,query,2))!=0)return r;
	if(!rmi_present(query,1))return ENOTSUP;
	chip->objects=chip->f12.data+rmi_present(query,0);
	return 0;
}

static int rmi_start(i2c_touch*ts){
	rmi_touch*chip=ts->chip;
	uint8_t ctrl;
	int r;
	if((r=rmi_write(ts,chip->report,255))!=0)return r;
	for(unsigned i=0;i<chip->irq_count;i++)
		if((r=rmi_write(ts,chip->f01.control+1+i,chip->interrupts[i]))!=0)return r;
	if((r=rmi_read(ts,chip->f01.control,&ctrl,1))!=0)return r;
	return rmi_write(ts,chip->f01.control,(ctrl&~3U)|0x80);
}

static int rmi_stop(i2c_touch*ts){
	rmi_touch*chip=ts->chip;
	uint8_t ctrl;
	int r=rmi_read(ts,chip->f01.control,&ctrl,1);
	return r?r:rmi_write(ts,chip->f01.control,(ctrl&~3U)|1);
}

static int rmi_events(i2c_touch*ts){
	rmi_touch*chip=ts->chip;
	uint8_t status[9],objects[8*TOUCH_CONTACTS];
	int r;
	if((r=rmi_read(ts,chip->f01.data,status,1+chip->irq_count))!=0)return r;
	if(status[0]&0x40)return EBUSY;
	if(status[0]&0x80){
		memzero(ts->contacts,sizeof(ts->contacts));
		return rmi_start(ts);
	}
	if((r=rmi_read(ts,chip->objects,objects,8*ts->slots))!=0)return r;
	for(unsigned i=0;i<ts->slots;i++){
		uint8_t*p=objects+8*i;
		bool active=p[0]==1||p[0]==6;
		touch_contact(ts,i,active,p[1]|((unsigned)p[2]<<8),p[3]|((unsigned)p[4]<<8),p[5]);
	}
	return 0;
}

const touch_protocol touch_rmi4={
	.name="Synaptics RMI4 touchscreen",.prefix="synaptics",.private_size=sizeof(rmi_touch),
	.identify=rmi_identify,.start=rmi_start,.stop=rmi_stop,.read=rmi_events,
};

static const touch_protocol rmi_mainline={
	.name="Synaptics RMI4 touchscreen",.private_size=sizeof(rmi_touch),
	.identify=rmi_identify,.start=rmi_start,.stop=rmi_stop,.read=rmi_events,
};

static of_match rmi_matches[]={
	{"synaptics,dsx-i2c-force",&touch_rmi4},{"syna,rmi4-i2c",&rmi_mainline},{NULL,NULL},
};

static driver rmi_driver={
	.id="synaptics-rmi4",.name="Synaptics RMI4 I2C touchscreen",.type=DRIVER_GENERIC,
	.data_size=sizeof(i2c_touch),.probe=touch_probe,.remove=touch_remove,.of=rmi_matches,
};
REGISTER_DRIVER(rmi_driver);
