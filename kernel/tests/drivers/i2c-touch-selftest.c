/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "i2c-touch-test"
#include"../../drivers/interaction/input/touchscreen/i2c-touch.h"
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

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
	bool bad_info,bad_type,bad_chip,short_info;
	int info_error;
	unsigned system_info,info_requests;
	unsigned bound_x,bound_y;
	unsigned firmware,config,project,protocol;
	unsigned x,y;
	uint8_t fifo[4][8],scans[8];
	unsigned fifo_count,fifo_pos,fifo_reads,scan_count;
	bool queued_fifo,streaming_fifo;
	int fifo_error,scan_error;
}touch_fixture;

typedef struct touch_supply_fixture{
	device provider,touch;
	i2c_touch ts;
	regulator_desc desc;
	regulator_config config;
	regulator_dev*rdev;
	fdt tree;
}touch_supply_fixture;

static int touch_fake_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	touch_fixture*f=adapter->algo_data;
	*done=0;
	if(f->absent)return ENXIO;
	if(count==1){
		if(f->ftm5&&msgs[0].buf[0]==0xa0){
			if(msgs[0].len!=3||msgs[0].buf[1]||msgs[0].buf[2]>1)return EINVAL;
			if(f->scan_count>=ARRAY_SIZE(f->scans))return EOVERFLOW;
			f->scans[f->scan_count++]=msgs[0].buf[2];
			if(f->scan_error)return f->scan_error;
		}
		if(f->ftm5&&msgs[0].buf[0]==0xa4)f->info_requests++;
		if(f->ts.protocol==&touch_rmi4&&msgs[0].len==2&&msgs[0].buf[0]==255)f->page=msgs[0].buf[1];
		*done=1;return 0;
	}
	if(count!=2||!msgs[0].len||!(msgs[1].flags&I2C_M_RD))return EINVAL;
	memzero(msgs[1].buf,msgs[1].len);
	if(f->ts.protocol==&touch_st_fts){
		if(f->ftm5&&f->queued_fifo&&msgs[0].buf[0]==0x86){
			f->fifo_reads++;
			if(f->fifo_error)return f->fifo_error;
			if(msgs[0].len!=1||!msgs[1].len||msgs[1].len%8||msgs[1].len>256)return EINVAL;
			for(unsigned at=0;at<msgs[1].len;at+=8){
				if(f->streaming_fifo){
					const uint8_t motion[]={0x23,0x21,0x56,0x93,0x32,0,0,31};
					memcpy(msgs[1].buf+at,motion,8);
				}else if(f->fifo_pos<f->fifo_count)memcpy(msgs[1].buf+at,f->fifo[f->fifo_pos++],8);
			}
		}else if(f->ftm5&&msgs[0].buf[0]==0xfa&&msgs[1].len==2){
			msgs[1].buf[0]=0x36,msgs[1].buf[1]=0x39;
		}else if(f->ftm5&&msgs[0].buf[0]==0xa6){
			f->system_info++;
			if(f->info_error)return f->info_error;
			if(f->short_info){*done=1;return 0;}
			if(msgs[0].len!=3||msgs[0].buf[1]||msgs[0].buf[2]||msgs[1].len!=84)return EINVAL;
			msgs[1].buf[0]=f->bad_info?0:0xa5,msgs[1].buf[1]=f->bad_type?2:1;
			msgs[1].buf[7]=2,msgs[1].buf[10]=f->bad_chip?0:0x39,msgs[1].buf[11]=0x36;
			msgs[1].buf[16]=f->firmware,msgs[1].buf[17]=f->firmware>>8;
			msgs[1].buf[20]=f->config,msgs[1].buf[21]=f->config>>8;
			msgs[1].buf[22]=f->project,msgs[1].buf[23]=f->project>>8;
			msgs[1].buf[31]=f->protocol;
			msgs[1].buf[80]=f->bound_x,msgs[1].buf[81]=f->bound_x>>8;
			msgs[1].buf[82]=f->bound_y,msgs[1].buf[83]=f->bound_y>>8;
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
			f->bound_x=2247,f->bound_y=1079;
			f->ts.prop.max_x=f->ts.prop.max_y=0;
			check(!touch_detect(&f->ts)&&f->ts.prop.max_x==2247&&f->ts.prop.max_y==1079);
			check(f->system_info==1&&!f->info_requests);
			f->queued_fifo=true;
			memzero(f->ts.contacts,sizeof(f->ts.contacts));
			f->fifo[0][0]=3,f->fifo[0][7]=1;
			f->fifo[1][0]=0x43,f->fifo[1][1]=1;
			f->fifo_count=2;
			check(!protocols[i]->start(&f->ts));
			check(f->fifo_pos==2&&f->fifo_reads==2&&f->scan_count==1&&f->scans[0]==1);
			check(!f->ts.contacts[2].active);
			const uint8_t down[]={0x13,0x21,0x56,0x93,0x32,0,0,0};
			memcpy(f->fifo[0],down,8);
			f->fifo_pos=0,f->fifo_count=1;
			check(!protocols[i]->read(&f->ts)&&f->ts.contacts[2].active);
			check(f->ts.contacts[2].x==0x356&&f->ts.contacts[2].y==0x329&&f->scan_count==1);
			memzero(f->fifo,sizeof(f->fifo));
			f->fifo[0][0]=3,f->fifo[0][7]=1;
			f->fifo[1][0]=0x43,f->fifo[1][1]=5;
			f->fifo_pos=0,f->fifo_count=2;
			check(!protocols[i]->read(&f->ts)&&!f->ts.contacts[2].active);
			check(f->fifo_pos==2&&f->scan_count==2&&f->scans[1]==1);
			f->fifo_pos=0,f->scan_error=ETIMEDOUT;
			check(protocols[i]->read(&f->ts)==ETIMEDOUT&&f->scan_count==3);
			f->scan_error=0;
			check(!protocols[i]->read(&f->ts)&&f->scan_count==4&&f->scans[3]==1);
			check(!protocols[i]->stop(&f->ts)&&f->scan_count==5&&!f->scans[4]);
			f->fifo_pos=0;
			check(!protocols[i]->read(&f->ts)&&f->scan_count==5);
			f->fifo_error=EIO;
			check(protocols[i]->start(&f->ts)==EIO&&f->scan_count==5);
			f->fifo_error=0,f->fifo_pos=0;
			check(!protocols[i]->start(&f->ts)&&f->scan_count==6&&f->scans[5]==1);
			f->streaming_fifo=true,f->fifo_reads=0;
			check(!protocols[i]->read(&f->ts)&&f->fifo_reads==2);
			check(f->ts.contacts[2].active&&f->ts.contacts[2].x==0x356&&f->ts.contacts[2].y==0x329);
			f->streaming_fifo=false;
			f->queued_fifo=false;
			f->x=0x356,f->y=0x789;
			f->events=0;
			check(protocols[i]->read(&f->ts)==0&&f->ts.contacts[2].active&&f->ts.contacts[2].x==0x356&&f->ts.contacts[2].y==1079);
			f->events=0,f->release=true;
			check(protocols[i]->read(&f->ts)==0&&!f->ts.contacts[2].active);
			fdt tree=zalloc(1024);
			if(!tree||fdt_create_empty_tree(tree,1024)){free(tree);failed++;break;}
			f->dev.of=(of_node){.fdt=&tree,.node=0};
			for(unsigned binding=0;binding<2;binding++){
				check(!fdt_create_empty_tree(tree,1024));
				check(!fdt_setprop_string(tree,0,"compatible","st,fts"));
				if(!binding)check(!fdt_setprop_u32(tree,0,"fts,irq-flags",0x2008));
				f->ts.prop=(touchscreen_properties){0};
				check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts));
				check(f->ts.prop.max_x==2247&&f->ts.prop.max_y==1079);
				f->ts.input=(input_dev){.name="i2c-touch-geometry-test",.dev=&f->dev,.kind=INPUT_DEVICE_TOUCHSCREEN};
				check(!input_set_abs_params(&f->ts.input,ABS_MT_POSITION_X,0,f->ts.prop.max_x,0,0,0));
				check(!input_set_abs_params(&f->ts.input,ABS_MT_POSITION_Y,0,f->ts.prop.max_y,0,0,0));
				int registered=input_register_device(&f->ts.input);
				check(!registered);
				if(registered)break;
				for(unsigned mask=0;mask<(binding?8U:1U);mask++){
					const char*flags[]={"touchscreen-inverted-x","touchscreen-inverted-y","touchscreen-swapped-x-y"};
					for(unsigned bit=0;bit<ARRAY_SIZE(flags);bit++){
						if(mask&BIT(bit))check(!fdt_setprop(tree,0,flags[bit],NULL,0));
						else (void)fdt_delprop(tree,0,flags[bit]);
					}
					check(!touchscreen_parse_properties(&f->ts.input,true,&f->ts.prop));
					check(f->ts.prop.max_x==2247&&f->ts.prop.max_y==1079&&
						f->ts.prop.invert_x==!!(mask&1)&&f->ts.prop.invert_y==!!(mask&2)&&f->ts.prop.swap_x_y==!!(mask&4));
					check(f->ts.input.absinfo[ABS_MT_POSITION_X].maximum==((mask&4)?1079:2247)&&
						f->ts.input.absinfo[ABS_MT_POSITION_Y].maximum==((mask&4)?2247:1079));
					for(unsigned endpoint=0;endpoint<5;endpoint++){
						f->x=endpoint==4?71:endpoint&1?2247:0,f->y=endpoint==4?132:endpoint&2?1079:0;
						f->events=0,f->release=false;
						check(!protocols[i]->read(&f->ts)&&f->ts.contacts[2].x==f->x&&f->ts.contacts[2].y==f->y);
						unsigned x=mask&1?2247-f->x:f->x,y=mask&2?1079-f->y:f->y;
						touchscreen_report_pos(&f->ts.input,&f->ts.prop,f->ts.contacts[2].x,f->ts.contacts[2].y,true);
						check(f->ts.input.absinfo[ABS_MT_POSITION_X].value==((mask&4)?y:x)&&
							f->ts.input.absinfo[ABS_MT_POSITION_Y].value==((mask&4)?x:y));
					}
					/* Reparse starts from controller axes, not the last swapped axes. */
					check(!input_set_abs_params(&f->ts.input,ABS_MT_POSITION_X,0,2247,0,0,0));
					check(!input_set_abs_params(&f->ts.input,ABS_MT_POSITION_Y,0,1079,0,0,0));
				}
				check(!input_unregister_device(&f->ts.input));
				check(!fdt_setprop_u32(tree,0,binding?"touchscreen-size-x":"fts,x-max",binding?1080:1079));
				check(!fdt_setprop_u32(tree,0,binding?"touchscreen-size-y":"fts,y-max",binding?2248:2247));
				check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts));
				check(f->ts.prop.max_x==1079&&f->ts.prop.max_y==2247);
			}
			check(!fdt_create_empty_tree(tree,1024));
			for(unsigned fault=0;fault<8;fault++){
				f->bad_info=fault==0,f->bad_type=fault==1,f->bad_chip=fault==2,f->short_info=fault==3;
				f->info_error=fault==4?ETIMEDOUT:0;
				f->bound_x=fault==5?0:fault==6?4096:2247,f->bound_y=fault==7?0:1079;
				f->ts.prop=(touchscreen_properties){0};
				check(!touch_detect(&f->ts)&&touch_geometry(&f->ts)==EINVAL);
				check(!fdt_setprop_u32(tree,0,"touchscreen-size-x",800)&&!fdt_setprop_u32(tree,0,"touchscreen-size-y",1280));
				check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts)&&f->ts.prop.max_x==799&&f->ts.prop.max_y==1279);
				check(!fdt_delprop(tree,0,"touchscreen-size-x")&&!fdt_delprop(tree,0,"touchscreen-size-y"));
			}
			f->bad_info=f->bad_type=f->bad_chip=f->short_info=false,f->info_error=0;
			f->bound_x=f->bound_y=4095;
			check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts)&&f->ts.prop.max_x==4095&&f->ts.prop.max_y==4095);
			f->x=f->y=4095,f->events=0,f->release=false;
			check(!protocols[i]->read(&f->ts)&&f->ts.contacts[2].x==4095&&f->ts.contacts[2].y==4095);
			check(!f->info_requests);
			f->bound_x=2247,f->bound_y=1079;
			for(unsigned variant=0;variant<5;variant++){
				f->firmware=variant==1?0x55:0x54;
				f->config=variant==2?0x25:0x24;
				f->project=variant==3?1:0;
				f->protocol=variant==4?1:0;
				check(!touch_detect(&f->ts)&&!touch_geometry(&f->ts));
				check(f->ts.prop.max_x==(variant?2247:1079)&&f->ts.prop.max_y==(variant?1079:2247));
				if(variant)continue;
				for(unsigned corner=0;corner<4;corner++){
					f->x=corner&1?1079:0,f->y=corner&2?2247:0;
					f->events=0,f->release=false;
					check(!protocols[i]->read(&f->ts)&&f->ts.contacts[2].x==f->x&&f->ts.contacts[2].y==f->y);
				}
				check(!fdt_setprop_u32(tree,0,"touchscreen-size-x",800)&&!fdt_setprop_u32(tree,0,"touchscreen-size-y",1280));
				check(!touch_geometry(&f->ts)&&f->ts.prop.max_x==799&&f->ts.prop.max_y==1279);
				check(!fdt_delprop(tree,0,"touchscreen-size-x")&&!fdt_delprop(tree,0,"touchscreen-size-y"));
			}
			f->firmware=f->config=f->project=f->protocol=0;
			free(tree);
			f->dev.of=(of_node){0};
			f->ftm5=false;
		}
		free(f->ts.chip);
	}
	{
		touch_supply_fixture*s=zalloc(sizeof(*s));
		int provider_node,touch_node,power_error;
		check(s);
		if(!s)goto out_supply;
		s->tree=zalloc(1024);
		check(s->tree);
		if(!s->tree)goto out_supply;
		s->desc=(regulator_desc){
			.name="i2c-touch-test-vcc",.n_voltages=1,.fixed_uV=1800000,
		};
		check(!fdt_create_empty_tree(s->tree,1024));
		provider_node=fdt_add_subnode(s->tree,0,"vcc_i2c");
		check(provider_node>=0&&!fdt_setprop_u32(s->tree,provider_node,"phandle",0x221));
		touch_node=fdt_add_subnode(s->tree,0,"touch");
		check(touch_node>=0&&!fdt_setprop_u32(s->tree,touch_node,"vcc_i2c-supply",0x221));
		provider_node=of_path_offset(s->tree,"/vcc_i2c");
		touch_node=of_path_offset(s->tree,"/touch");
		check(provider_node>=0&&touch_node>=0);
		s->provider.of=(of_node){.fdt=&s->tree,.node=provider_node};
		s->config=(regulator_config){.dev=&s->provider,.of_node=&s->provider.of};
		s->rdev=regulator_register(&s->desc,&s->config);
		check(s->rdev);
		s->touch.of=(of_node){.fdt=&s->tree,.node=touch_node};
		s->ts.dev=&s->touch;
		{
			of_phandle_args args;
			check(!of_parse_phandle_with_fixed_args(
				&s->touch.of,"vcc_i2c-supply",0,0,&args
			)&&args.node.node==provider_node);
		}
		power_error=touch_power(&s->ts);
		check(!power_error&&s->ts.enabled==1);
		if(power_error||s->ts.enabled!=1)
			log_error("touch power: %d, enabled %u, errno %d",
				power_error,s->ts.enabled,errno);
		if(s->ts.enabled){
			check(!regulator_disable(s->ts.supplies[0]));
			regulator_put(s->ts.supplies[0]);
		}
		if(s->rdev)check(!regulator_unregister(s->rdev));
out_supply:
		if(s){
			free(s->tree);
			free(s);
		}
	}
	check(i2c_del_adapter(&f->adapter)==0);
	/* The pinctrl state comes from the node: the one "_active" name, else "default". */
	{
		static uint8_t states[1024] __attribute__((aligned(8)));
		static fdt states_handle=states;
		char state[64];
		fdt_create_empty_tree(states,sizeof(states));
		int primary=fdt_add_subnode(states,0,"primary");
		fdt_setprop(states,primary,"pinctrl-names","pmx_ts_active\0pmx_ts_suspend",29);
		int second=fdt_add_subnode(states,0,"second");
		fdt_setprop(states,second,"pinctrl-names","pmx_sec_ts_active\0pmx_sec_ts_suspend",37);
		int mainline=fdt_add_subnode(states,0,"mainline");
		fdt_setprop_string(states,mainline,"pinctrl-names","default");
		int twice=fdt_add_subnode(states,0,"twice");
		fdt_setprop(states,twice,"pinctrl-names","a_active\0b_active",18);
		int none=fdt_add_subnode(states,0,"none");
		of_node node={.fdt=&states_handle};
		node.node=fdt_path_offset(states,"/primary");
		check(!i2c_touch_active_state(&node,state,sizeof(state))&&!strcmp(state,"pmx_ts_active"));
		node.node=fdt_path_offset(states,"/second");
		check(!i2c_touch_active_state(&node,state,sizeof(state))&&!strcmp(state,"pmx_sec_ts_active"));
		node.node=fdt_path_offset(states,"/mainline");
		check(!i2c_touch_active_state(&node,state,sizeof(state))&&!strcmp(state,"default"));
		node.node=fdt_path_offset(states,"/twice");
		check(i2c_touch_active_state(&node,state,sizeof(state))==EINVAL);
		node.node=fdt_path_offset(states,"/none");
		check(!i2c_touch_active_state(&node,state,sizeof(state))&&!strcmp(state,"default"));
		(void)primary;(void)second;(void)mainline;(void)twice;(void)none;
	}
	log_info("I2C touch self test: %u passed, %u failed",passed,failed);
	free(f);
	return failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(i2c_touch,"i2c-touch","I2C touch identity and frame checks",touch_test,SELFTEST_DEFAULT);
