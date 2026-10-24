/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "spmi-haptics-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/qcom-spmi-haptics.h"

typedef struct haptics_fixture{
	device dev,bus;
	qcom_haptics h;
	spmi_controller spmi;
	fdt tree;
	uint64_t dt[512];
	uint8_t regs[256];
	unsigned plays,fault;
}haptics_fixture;

static int haptics_read(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,uint8_t*buf,size_t length){
	haptics_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr+length>sizeof(f->regs))return ERANGE;
	if(addr==f->fault)return EIO;
	memcpy(buf,f->regs+addr,length);
	return 0;
}

static int haptics_write(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,const uint8_t*buf,size_t length){
	haptics_fixture*f=c->private;
	(void)op;(void)sid;
	if(addr+length>sizeof(f->regs))return ERANGE;
	if(addr==f->fault)return EIO;
	memcpy(f->regs+addr,buf,length);
	if(addr==0x70&&buf[0])f->plays++;
	return 0;
}

static int haptics_test(void){
	static const spmi_controller_ops ops={.read=haptics_read,.write=haptics_write};
	haptics_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	int r=ENOMEM;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	f->tree=f->dt;
	f->fault=UINT_MAX;
	qcom_haptics*h=&f->h;
	h->dev=&f->dev;
	f->dev.of=(of_node){.fdt=&f->tree,.node=0};
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt))||
		fdt_setprop_string(f->tree,0,"compatible","qcom,qpnp-haptics")||
		fdt_setprop_u32(f->tree,0,"qcom,wave-play-rate-us",5000)||
		fdt_setprop_u32(f->tree,0,"qcom,max-play-time-ms",120)||
		fdt_setprop_u32(f->tree,0,"qcom,effect-max",1))goto out;
	const uint8_t predefined[]={0x3e,0x3e,0xbe,0xa0,0,0,0,0};
	if(fdt_setprop(f->tree,0,"qcom,effect-arry",predefined,sizeof(predefined)))goto out;
	f->spmi=(spmi_controller){.dev=&f->bus,.node={.fdt=&f->tree,.node=0},.ops=&ops,.private=f};
	strcpy(f->spmi.name,"haptics-test");
	if((r=spmi_controller_register(&f->spmi))!=0)goto out;
	h->spmi=(spmi_device){.controller=&f->spmi};
	mutex_init(&h->lock,"haptics-test");
	completion_init(&h->event,"haptics-test");
	r=hap_configure(h);
	check(!r&&h->max_play_ms==120&&h->wave_ms==40&&h->effect_count==1);
	if(r)goto out;
	h->input=(input_dev){.driver_data=h};
	if((r=input_set_capability(&h->input,EV_FF,FF_RUMBLE))!=0||
		(r=input_set_capability(&h->input,EV_FF,FF_PERIODIC))!=0||
		(r=input_set_capability(&h->input,EV_FF,FF_CUSTOM))!=0||
		(r=input_ff_create(&h->input,HAP_EFFECTS))!=0)goto out;
	h->input.ff->upload=hap_upload;h->input.ff->playback=hap_playback;
	int16_t selection[]={0,0,0};
	input_ff_effect effect={.type=FF_PERIODIC,.id=-1,
		.u.periodic={.waveform=FF_CUSTOM,.magnitude=32767,.custom_len=3,.custom_data=selection}};
	check(!input_ff_upload(&h->input,&effect,f)&&!h->input.ff->effects[effect.id].u.periodic.custom_data);
	check(!hap_playback(&h->input,effect.id,1)&&h->end-h->start==40);
	check(!hap_step(h,h->start)&&h->playing==65535&&!memcmp(f->regs+0x60,predefined,8));
	check(!hap_step(h,h->end)&&!h->playing&&!f->regs[0x70]);
	int16_t samples[]={32767,16384,0,-16384,-32768,0,32767,0};
	input_ff_effect custom={.type=FF_PERIODIC,.id=-1,.replay={.length=50,.delay=5},
		.u.periodic={.waveform=FF_CUSTOM,.magnitude=32767,.custom_len=8,.custom_data=samples}};
	check(!input_ff_upload(&h->input,&custom,f));
	memzero(samples,sizeof(samples));
	check(h->effects[custom.id].samples[0]==0x3e&&h->effects[custom.id].samples[4]==0xbe);
	check(!hap_playback(&h->input,custom.id,100)&&h->end-h->start==120);
	check(!hap_step(h,h->start-1)&&!h->playing);
	check(!hap_step(h,h->start)&&f->regs[0x60]==0x3e&&f->regs[0x64]==0xbe);
	unsigned plays=f->plays;
	check(!hap_step(h,h->start+40)&&f->plays==plays+1);
	check(!hap_playback(&h->input,effect.id,0)&&h->playing);
	check(!hap_playback(&h->input,custom.id,0)&&!h->playing);
	selection[0]=1;
	check(input_ff_upload(&h->input,&effect,f)==ERANGE);
	selection[0]=0;
	effect.replay.length=121;
	check(input_ff_upload(&h->input,&effect,f)==EINVAL);
	effect.replay.length=0;
	custom.u.periodic.custom_len=7;
	check(input_ff_upload(&h->input,&custom,f)==EINVAL);
	custom.u.periodic.custom_len=8;custom.u.periodic.period=10;
	check(input_ff_upload(&h->input,&custom,f)==EINVAL);
	check(!hap_playback(&h->input,effect.id,1));
	f->regs[0x0a]=BIT(3);
	check(!hap_step(h,h->start)&&h->fault&&!h->playing&&!f->regs[0x70]);
	check(hap_playback(&h->input,effect.id,1)==ENODEV);
	f->regs[0x0a]=0;h->fault=false;
	check(!hap_playback(&h->input,effect.id,1));
	f->fault=0x60;
	check(hap_step(h,h->start)==EIO&&h->fault&&!f->regs[0x70]);
	f->fault=UINT_MAX;
	r=0;
out:
	input_ff_destroy(&f->h.input);
	if(f->spmi.registered)check(!spmi_controller_unregister(&f->spmi));
	free(f->h.predefined);free(f);
	log_info("SPMI haptics self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(spmi_haptics,"spmi-haptics","Haptic effects and playback limits",haptics_test,SELFTEST_DEFAULT);
