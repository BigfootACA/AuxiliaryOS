/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "i2c-touch-test"
#include"../../drivers/interaction/input/touchscreen/i2c-touch.h"
#include<kernel/tests/selftest.h>
#include<libfdt.h>

typedef struct touch_fixture{
	i2c_adapter adapter;
	i2c_client client;
	i2c_touch ts;
	device dev;
	uint8_t memory[256];
	unsigned events;
	uint8_t page;
	bool absent;
	bool ftm5,release;
	unsigned system_info;
	unsigned x,y;
}touch_fixture;

static int touch_fake_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	touch_fixture*f=adapter->algo_data;
	*done=0;
	if(f->absent)return ENXIO;
	if(count==1){
		if(f->ftm5&&msgs[0].buf[0]==0xa4)f->system_info++;
		if(f->ts.protocol==&touch_rmi4&&msgs[0].len==2&&msgs[0].buf[0]==255)f->page=msgs[0].buf[1];
		*done=1;return 0;
	}
	if(count!=2||!msgs[0].len||!(msgs[1].flags&I2C_M_RD))return EINVAL;
	memzero(msgs[1].buf,msgs[1].len);
	if(f->ts.protocol==&touch_st_fts){
		if(f->ftm5&&msgs[0].buf[0]==0xfa&&msgs[1].len==2){
			msgs[1].buf[0]=0x36,msgs[1].buf[1]=0x39;
		}else if(f->ftm5&&msgs[0].buf[0]==0xa6){
			f->system_info++;
			return EIO;
		}else if(f->ftm5&&msgs[0].buf[0]==0x86&&f->events++==0){
			uint8_t event[]={f->release?0x33:0x13,0x21,f->x,(f->x>>8)|((f->y&15)<<4),f->y>>4,0,0,0};
			memcpy(msgs[1].buf,event,MIN(msgs[1].len,sizeof(event)));
		}else if(!f->ftm5&&msgs[0].buf[0]==0xb6&&msgs[0].buf[2]==4&&msgs[1].len==3){
			msgs[1].buf[1]=0x36;
			msgs[1].buf[2]=0x70;
		}else if(msgs[0].buf[0]==0x85&&f->events++==0){
			const uint8_t event[]={3,0x12,0x12,0x45,0x36,25,0,0};
			memcpy(msgs[1].buf,event,MIN(msgs[1].len,sizeof(event)));
		}
	}else{
		unsigned offset=msgs[0].buf[0];
		if(f->ts.protocol==&touch_mxt&&offset==0x40&&f->events++){
			msgs[1].buf[0]=255;*done=2;return 0;
		}
		if(f->ts.protocol==&touch_rmi4){
			if(f->page){*done=2;return 0;}
			if(offset==0x45){
				const uint8_t query[]={0,255,255,255,31};
				memcpy(msgs[1].buf,query,MIN(msgs[1].len,sizeof(query)));*done=2;return 0;
			}
			if(offset==0x47){msgs[1].buf[0]=2;*done=2;return 0;}
			if(offset==0x48&&msgs[1].len==2){msgs[1].buf[1]=3;*done=2;return 0;}
		}
		if(offset+msgs[1].len>sizeof(f->memory))return EINVAL;
		memcpy(msgs[1].buf,f->memory+offset,msgs[1].len);
	}
	*done=2;
	return 0;
}

static const i2c_algorithm touch_fake_algorithm={.master_xfer=touch_fake_xfer};

static int touch_test(void){
	touch_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	int r;
	if(!f)return ENOMEM;
	#define check(condition) do{if(condition)passed++;else{failed++;log_error("FAIL: %s",#condition);}}while(0)
	f->adapter=(i2c_adapter){.nr=-1,.algo=&touch_fake_algorithm,.algo_data=f};
	strcpy(f->adapter.name,"touch-test");
	if((r=i2c_add_adapter(&f->adapter))!=0){free(f);return r;}
	f->client=(i2c_client){.addr=0x38,.adapter=&f->adapter};
	f->ts.bus.client=&f->client;
	f->ts.dev=&f->dev;
	f->ts.prop=(touchscreen_properties){.max_x=1079,.max_y=2339};
	const touch_protocol*protocols[]={&touch_focal,&touch_ft5x46,&touch_mxt,&touch_st_fts,&touch_rmi4};
	for(unsigned i=0;i<ARRAY_SIZE(protocols);i++){
		f->ts.protocol=protocols[i];
		f->ts.chip=zalloc(protocols[i]->private_size?:1);
		if(!f->ts.chip){failed++;break;}
		f->absent=true;
		check(touch_detect(&f->ts)==ENODEV);
		f->absent=false;
		if(i==0){
			check(touch_detect(&f->ts)==ENODEV);
			f->memory[0xa3]=0x87;
			f->memory[0x9f]=0x19;
			check(touch_detect(&f->ts)==0&&f->ts.slots==10);
			memset(f->memory,255,63);
			f->memory[0]=0;f->memory[2]=1;
			f->memory[3]=0;f->memory[4]=123;f->memory[5]=0x20;f->memory[6]=234;f->memory[7]=42;
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[2].active&&f->ts.contacts[2].x==123&&f->ts.contacts[2].y==234);
			f->memory[2]=0;f->memory[3]=0x40;
			check(protocols[i]->read(&f->ts)==0&&!f->ts.contacts[2].active);
			f->memory[2]=11;
			check(protocols[i]->read(&f->ts)==EPROTO);
		}else if(i==2){
			const uint8_t table[]={
				0xa6,0x14,0x10,0xe8,30,40,3,
				5,0x40,0,7,0,0,7,0x60,0,1,0,0,100,0x70,0,31,0,12,
				0x0e,0x30,0xa2,
			};
			memzero(f->memory,sizeof(f->memory));
			memcpy(f->memory,table,sizeof(table));
			f->memory[0x7d]=0x37;f->memory[0x7e]=4;
			f->memory[0x88]=0x23;f->memory[0x89]=9;
			check(touch_detect(&f->ts)==0&&f->ts.slots==10&&f->ts.prop.max_x==1079&&f->ts.prop.max_y==2339);
			const uint8_t event[]={3,0x90,0x23,1,0x56,4,0};
			memcpy(f->memory+0x40,event,sizeof(event));
			f->events=0;
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[0].active&&f->ts.contacts[0].x==0x123&&f->ts.contacts[0].y==0x456);
			f->memory[0]^=1;
			check(touch_detect(&f->ts)==ENODEV);
		}else if(i==3){
			f->events=0;
			check(touch_detect(&f->ts)==0);
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[2].active&&f->ts.contacts[2].x==0x123&&f->ts.contacts[2].y==0x456);
		}else if(i==4){
			const uint8_t f01[]={0x10,0,0x20,0x30,1,1},f12[]={0x40,0,0x60,0x90,1,0x12};
			memzero(f->memory,sizeof(f->memory));
			memcpy(f->memory+0xe9,f01,sizeof(f01));
			memcpy(f->memory+0xe3,f12,sizeof(f12));
			f->memory[0x10]=1;f->memory[0x44]=5;
			f->memory[0x68]=0x37;f->memory[0x69]=4;
			f->memory[0x6a]=0x7f;f->memory[0x6b]=7;
			f->memory[0x78]=10;
			check(touch_detect(&f->ts)==0&&f->ts.slots==10&&f->ts.prop.max_x==1079&&f->ts.prop.max_y==1919);
			const uint8_t event[]={1,0x23,1,0x56,4,20,1,1};
			memcpy(f->memory+0x91,event,sizeof(event));
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[0].active&&f->ts.contacts[0].x==0x123&&f->ts.contacts[0].y==0x456);
		}
		if(i==3){
			f->ftm5=true;
			f->ts.prop.max_x=f->ts.prop.max_y=0;
			check(!touch_detect(&f->ts)&&!f->ts.prop.max_x&&!f->ts.prop.max_y&&!f->system_info);
			f->ts.prop.max_x=1079,f->ts.prop.max_y=2247;
			f->x=0x356,f->y=0x789;
			f->events=0;
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[2].active&&f->ts.contacts[2].x==0x356&&f->ts.contacts[2].y==0x789);
			f->events=0,f->release=true;
			check(protocols[i]->read(&f->ts)==0&&!f->ts.contacts[2].active);
			fdt tree=zalloc(1024);
			if(!tree||fdt_create_empty_tree(tree,1024)){free(tree);failed++;break;}
			f->dev.of=(of_node){.fdt=&tree,.node=0};
			f->ts.prop=(touchscreen_properties){0};
			check(touch_geometry(&f->ts)==EINVAL);
			for(unsigned binding=0;binding<2;binding++){
				check(!fdt_setprop_u32(tree,0,binding?"touchscreen-size-x":"fts,x-max",binding?1080:1079));
				check(!fdt_setprop_u32(tree,0,binding?"touchscreen-size-y":"fts,y-max",binding?2248:2247));
				check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts)&&!f->system_info);
				check(f->ts.prop.max_x==1079&&f->ts.prop.max_y==2247);
				for(unsigned endpoint=0;endpoint<4;endpoint++){
					f->x=endpoint&1?1079:0,f->y=endpoint&2?2247:0;
					f->events=0,f->release=false;
					check(!protocols[i]->read(&f->ts)&&f->ts.contacts[2].x==f->x&&f->ts.contacts[2].y==f->y);
				}
			}
			free(tree);
			f->dev.of=(of_node){0};
			f->ftm5=false;
		}
		free(f->ts.chip);
	}
	check(i2c_del_adapter(&f->adapter)==0);
	log_info("I2C touch self test: %u passed, %u failed",passed,failed);
	free(f);
	return failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(i2c_touch,"i2c-touch","I2C touch identity and frame checks",touch_test,SELFTEST_DEFAULT);
