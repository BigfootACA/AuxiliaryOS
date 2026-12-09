/* SPDX-License-Identifier: GPL-2.0-only */
/* HAP530 direct haptics resource and safety binding. */

#define TAG "qcom-hv-haptics"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/reboot.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include"qcom-hv-haptics.h"

#define HV_HAP_ADDR_ALIGN 0x100U
#define HV_HAP_VMAX_MIN_UV 50000U
#define HV_HAP_VMAX_MAX_UV 10000000U
#define HV_HAP_LRA_MIN_US 5U
#define HV_HAP_LRA_MAX_US 20475U

#define HV_HAP_REVISION1_REG 0x00U /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:41-49 */
#define HV_HAP_FAULT_STATUS_REG 0x0cU /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:75-78 */
#define HV_HAP_SC_BIT BIT(2)
#define HV_HAP_AUTO_RES_ERR_BIT BIT(1)
#define HV_HAP_HPRW_RDY_FAULT_BIT BIT(0)
#define HV_HAP_EN_CTL_REG 0x46U /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:94 */
#define HV_HAP_ENABLE_BIT BIT(7)
#define HV_HAP_VMAX_REG 0x48U /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:101-108 */
#define HV_HAP_VMAX_STEP_MV 50U
#define HV_HAP_DRV_WF_SEL_REG 0x49U /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:110 */
#define HV_HAP_SINE_SHAPE 1U
#define HV_HAP_SPMI_PLAY_REG 0x4cU /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:120-124 */
#define HV_HAP_PLAY_BIT BIT(7)
#define HV_HAP_DIRECT_SOURCE 1U
#define HV_HAP_DIRECT_AMP_REG 0x26U /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:335 */
#define HV_HAP_TLRA_MSB_REG 0x5cU /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:158-163 */
#define HV_HAP_TLRA_LSB_REG 0x5dU /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:158-163 */
#define HV_HAP_HPWR_INTF_REG 0x0bU /* kernel_platform/msm-kernel/drivers/input/misc/qcom-hv-haptics.c:80-84 */
#define HV_HAP_HPWR_READY_MASK 0x03U
#define HV_HAP_REVISION_MAJOR 5U
#define HV_HAP_STOP_POLL_MS 1U
#define HV_HAP_STOP_POLLS 10U

static int hv_read(spmi_device*device,uint16_t reg,uint8_t*value){
	return spmi_read(device,reg,value,1);
}

static int hv_write(spmi_device*device,uint16_t reg,uint8_t value){
	return spmi_write(device,reg,&value,1);
}

static bool hv_has_compatible(of_node*node,const char*name){
	return of_is_compatible(node,name);
}

static bool hv_property_present(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	int length;
	return tree&&fdt_getprop(tree,node->node,name,&length)!=NULL;
}

static int hv_reg_value(of_node*node,int index,uint16_t*value){
	uint32_t parsed;
	if(of_read_u32_index(node,"reg",index,&parsed)||parsed>UINT16_MAX||
		(parsed&(HV_HAP_ADDR_ALIGN-1U)))return EINVAL;
	*value=(uint16_t)parsed;
	return 0;
}

static int hv_read_vmax(of_node*node,bool downstream,uint32_t*value){
	uint32_t parsed;
	int r;
	if(downstream){
		if(of_count_u32(node,"qcom,vmax-mv")!=1)return EINVAL;
		r=of_read_u32(node,"qcom,vmax-mv",&parsed);
		if(r)return r==-FDT_ERR_NOTFOUND?EINVAL:EINVAL;
		if(!parsed||parsed>HV_HAP_VMAX_MAX_UV/1000U)return ERANGE;
		parsed=(parsed/50U)*50U;
		if(parsed<HV_HAP_VMAX_MIN_UV/1000U)return ERANGE;
		*value=parsed*1000U;
		return 0;
	}
	if(of_count_u32(node,"qcom,vmax-microvolt")!=1)return EINVAL;
	r=of_read_u32(node,"qcom,vmax-microvolt",&parsed);
	if(r)return r==-FDT_ERR_NOTFOUND?EINVAL:EINVAL;
	if(parsed<HV_HAP_VMAX_MIN_UV||parsed>HV_HAP_VMAX_MAX_UV||
		parsed%HV_HAP_VMAX_MIN_UV)return ERANGE;
	*value=parsed;
	return 0;
}

static int hv_read_lra(of_node*node,bool downstream,uint32_t*value){
	uint32_t parsed;
	if(of_count_u32(node,"qcom,lra-period-us")!=1)return EINVAL;
	int r=of_read_u32(node,"qcom,lra-period-us",&parsed);
	if(r)return r==-FDT_ERR_NOTFOUND?EINVAL:EINVAL;
	if(parsed<HV_HAP_LRA_MIN_US||parsed>HV_HAP_LRA_MAX_US)return ERANGE;
	if(downstream)parsed=(parsed/HV_HAP_LRA_MIN_US)*HV_HAP_LRA_MIN_US;
	else if(parsed%HV_HAP_LRA_MIN_US)return ERANGE;
	*value=parsed;
	return 0;
}

static int hv_named_irq(of_node*node,unsigned*irq){
	int index=fdt_stringlist_search(of_node_get_fdt(node),node->node,
		"interrupt-names","fifo-empty");
	int count=of_count_u32(node,"interrupts");
	if(index<0||of_count_string(node,"interrupt-names")!=1||count<=0)return EINVAL;
	return of_read_u32_index(node,"interrupts",index,irq);
}

static int hv_validate_shape(of_node*node,bool downstream){
	uint32_t shape;
	char*text;
	int count;
	if(!downstream)return 0;
	count=of_count_u32(node,"qcom,drv-sig-shape");
	if(count<0&&count!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(count==0&&hv_property_present(node,"qcom,drv-sig-shape"))return EINVAL;
	if(count>1)return EINVAL;
	if(count==1&&!of_read_u32(node,"qcom,drv-sig-shape",&shape)&&shape!=1)return ENOTSUP;
	if(of_read_bool(node,"qcom,use-erm"))return ENOTSUP;
	count=of_count_u32(node,"qcom,hpwr-supply");
	if(count<0&&count!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(count==0&&hv_property_present(node,"qcom,hpwr-supply"))return EINVAL;
	if(count>0)return ENOTSUP;
	count=of_count_u32(node,"qcom,hpwr-voltage-mv");
	if(count<0&&count!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(count==0&&hv_property_present(node,"qcom,hpwr-voltage-mv"))return EINVAL;
	if(count>0)return ENOTSUP;
	if(of_read_bool(node,"qcom,hbst-ovp-trim"))return ENOTSUP;
	text=of_read_string(node,"qcom,actuator-type",NULL);
	if(text){
		bool bad=strcmp(text,"lra");
		free(text);
		if(bad)return ENOTSUP;
	}
	return 0;
}

int qcom_hv_hap_parse(of_node*node,qcom_hv_hap_config*config){
	bool mainline,downstream;
	int count,r;
	if(!node||!config)return EINVAL;
	memzero(config,sizeof(*config));
	mainline=hv_has_compatible(node,"qcom,pmih0108-haptics")&&
		hv_has_compatible(node,"qcom,spmi-haptics");
	downstream=hv_has_compatible(node,"qcom,hv-haptics");
	if(mainline==downstream)return ENOTSUP;
	count=of_count_u32(node,"reg");
	if(count!=(downstream?3:2))return EINVAL;
	if((r=hv_reg_value(node,0,&config->cfg))||(r=hv_reg_value(node,1,&config->ptn)))return r;
	if(config->cfg==config->ptn)return EINVAL;
	if(downstream){
		if((r=hv_reg_value(node,2,&config->hbst)))return r;
		if(config->hbst==config->cfg||config->hbst==config->ptn)return EINVAL;
		config->has_hbst=true;
	}else{
		if(of_count_string(node,"reg-names")!=2||
			fdt_stringlist_search(of_node_get_fdt(node),node->node,"reg-names","cfg")!=0||
			fdt_stringlist_search(of_node_get_fdt(node),node->node,"reg-names","ptn")!=1)return EINVAL;
	}
	if((r=hv_named_irq(node,&config->fifo_irq)))return r;
	if((r=hv_read_vmax(node,downstream,&config->vmax_uv))||
		(r=hv_read_lra(node,downstream,&config->lra_period_us))||
		(r=hv_validate_shape(node,downstream)))return r;
	return 0;
}

int qcom_hv_hap_validate_module(qcom_hv_haptics*h){
	uint8_t cfg_rev[2],ptn_rev[2],hpwr_status;
	uint16_t cfg_revision,ptn_revision;
	int r;
	if(!h)return EINVAL;
	if((r=spmi_read(&h->cfg,HV_HAP_REVISION1_REG,cfg_rev,2))||
		(r=spmi_read(&h->ptn,HV_HAP_REVISION1_REG,ptn_rev,2)))return r;
	cfg_revision=(uint16_t)cfg_rev[0]|((uint16_t)cfg_rev[1]<<8);
	ptn_revision=(uint16_t)ptn_rev[0]|((uint16_t)ptn_rev[1]<<8);
	if((cfg_revision>>8)!=HV_HAP_REVISION_MAJOR||
		(ptn_revision>>8)!=HV_HAP_REVISION_MAJOR)return ENODEV;
	if((r=hv_read(&h->cfg,HV_HAP_HPWR_INTF_REG,&hpwr_status)))return r;
	if((hpwr_status&HV_HAP_HPWR_READY_MASK)!=0&&
	   (hpwr_status&HV_HAP_HPWR_READY_MASK)!=3)return EIO;
	h->hw_vmax_uv=MIN(h->config.vmax_uv,HV_HAP_VMAX_MAX_UV);
	if(h->hw_vmax_uv<HV_HAP_VMAX_MIN_UV)return ERANGE;
	return 0;
}

static int hv_stop_locked(qcom_hv_haptics*h){
	int first=0,r;
	uint8_t status=0;
	/* Preserve the first error while attempting every available cutoff. */
	if((r=hv_write(&h->cfg,HV_HAP_SPMI_PLAY_REG,0))&&!first)first=r;
	for(unsigned tries=0;tries<HV_HAP_STOP_POLLS;tries++){
		r=hv_read(&h->cfg,HV_HAP_SPMI_PLAY_REG,&status);
		if(r){if(!first)first=r;break;}
		if(!(status&HV_HAP_PLAY_BIT))break;
		if(tries+1==HV_HAP_STOP_POLLS&&!first)first=EIO;
		task_msleep(HV_HAP_STOP_POLL_MS);
	}
	if((r=hv_write(&h->cfg,HV_HAP_EN_CTL_REG,0))&&!first)first=r;
	for(unsigned tries=0;tries<HV_HAP_STOP_POLLS;tries++){
		r=hv_read(&h->cfg,HV_HAP_HPWR_INTF_REG,&status);
		if(r){if(!first)first=r;break;}
		if((status&HV_HAP_HPWR_READY_MASK)==0)break;
		if(tries+1==HV_HAP_STOP_POLLS&&!first)first=EIO;
		task_msleep(HV_HAP_STOP_POLL_MS);
	}
	if(first)h->fault=true;
	else{
		h->playing=false;
		h->cooldown_until_ms=timer_read_milliseconds()+HV_HAP_MIN_OFF_MS;
	}
	return first;
}

static int hv_configure_direct_locked(qcom_hv_haptics*h){
	uint32_t vmax_mv=h->hw_vmax_uv/1000U;
	uint32_t period=h->config.lra_period_us/HV_HAP_LRA_MIN_US;
	uint8_t period_bytes[2];
	int r;
	if(!vmax_mv||vmax_mv>HV_HAP_VMAX_MAX_UV/1000U||
		!period||period>0xfff)return ERANGE;
	period_bytes[0]=(uint8_t)(period>>8)&0x0f;
	period_bytes[1]=(uint8_t)period;
	if((r=hv_write(&h->cfg,HV_HAP_VMAX_REG,
		(uint8_t)(vmax_mv/HV_HAP_VMAX_STEP_MV)))||
		(r=hv_write(&h->cfg,HV_HAP_DRV_WF_SEL_REG,HV_HAP_SINE_SHAPE))||
		(r=spmi_write(&h->cfg,HV_HAP_TLRA_MSB_REG,period_bytes,2))||
		(r=hv_write(&h->ptn,HV_HAP_DIRECT_AMP_REG,h->amplitude)))return r;
	return 0;
}

static int hv_start_locked(qcom_hv_haptics*h){
	uint64_t now=timer_read_milliseconds();
	int r;
	if(h->quiescing)return ENODEV;
	if(h->suspended)return EHOSTDOWN;
	if(h->fault)return EIO;
	if(h->playing)return EBUSY;
	if(now<h->cooldown_until_ms)return EAGAIN;
	if(!h->magnitude||!h->duration_ms)return EINVAL;
	h->amplitude=MAX(1U,(unsigned)((uint64_t)h->magnitude*255U/UINT16_MAX));
	if((r=hv_configure_direct_locked(h))){
		h->fault=true;
		return r;
	}
	/* Establish the absolute cutoff before any enable/play write. */
	h->deadline_ms=now+h->duration_ms;
	/* Keep playback active until cleanup proves cutoff and power-down. */
	h->playing=true;
	r=hv_write(&h->cfg,HV_HAP_EN_CTL_REG,HV_HAP_ENABLE_BIT);
	if(!r)r=hv_write(&h->cfg,HV_HAP_SPMI_PLAY_REG,
		HV_HAP_PLAY_BIT|HV_HAP_DIRECT_SOURCE);
	if(r){
		/* The first start error is returned even if a later cutoff fails. */
		(void)hv_stop_locked(h);
		h->fault=true;
		return r;
	}
	complete(&h->wake);
	return 0;
}

int qcom_hv_hap_step(qcom_hv_haptics*h,uint64_t now_ms){
	uint8_t status=0;
	int r;
	if(!h)return EINVAL;
	if(!h->playing)return 0;
	if((r=hv_read(&h->cfg,HV_HAP_FAULT_STATUS_REG,&status))){
		(void)hv_stop_locked(h);
		h->fault=true;
		return r;
	}
	if(status&(HV_HAP_SC_BIT|HV_HAP_AUTO_RES_ERR_BIT|HV_HAP_HPRW_RDY_FAULT_BIT)){
		(void)hv_stop_locked(h);
		h->fault=true;
		return EIO;
	}
	if(now_ms>=h->deadline_ms)return hv_stop_locked(h);
	return 0;
}

int qcom_hv_hap_quiesce(qcom_hv_haptics*h){
	int r=0;
	if(!h)return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	h->quiescing=true;
	complete_all(&h->wake);
	if(h->playing)r=hv_stop_locked(h);
	mutex_unlock(&h->lock);
	return r;
}

static void qcom_hv_hap_reboot(kern_reboot_notify_data*notify){
	qcom_hv_haptics*h=notify?notify->data:NULL;
	if(!h)return;
	if(notify->mode==REBOOT_SUSPEND)(void)qcom_hv_hap_suspend(h);
	else (void)qcom_hv_hap_quiesce(h);
}

int qcom_hv_hap_suspend(qcom_hv_haptics*h){
	int r=0;
	if(!h)return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	if(h->quiescing)r=ENODEV;
	else{
		h->suspended=true;
		if(h->playing)r=hv_stop_locked(h);
	}
	mutex_unlock(&h->lock);
	return r;
}

int qcom_hv_hap_resume(qcom_hv_haptics*h){
	int r=0;
	if(!h)return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	if(h->quiescing)r=ENODEV;
	else if(!h->suspended)r=0;
	else if((r=qcom_hv_hap_validate_module(h))==0&&
		(r=hv_configure_direct_locked(h))==0){
		h->suspended=false;
		h->fault=false;
	}
	mutex_unlock(&h->lock);
	return r;
}

int qcom_hv_hap_upload(input_dev*dev,input_ff_effect*effect,
	const input_ff_effect*old_effect){
	qcom_hv_haptics*h=dev?dev->driver_data:NULL;
	uint16_t magnitude;
	(void)old_effect;
	if(!h||!effect)return EINVAL;
	if(effect->type!=FF_RUMBLE||effect->direction||effect->trigger.button||
		effect->trigger.interval||effect->replay.delay||
		effect->replay.length<HV_HAP_MIN_MS||
		effect->replay.length>HV_HAP_MAX_MS)return EINVAL;
	magnitude=MAX(effect->u.rumble.strong_magnitude,
		effect->u.rumble.weak_magnitude);
	if(!magnitude)return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	if(h->quiescing||h->suspended){
		mutex_unlock(&h->lock);
		return h->suspended?EHOSTDOWN:ENODEV;
	}
	h->magnitude=magnitude;
	h->duration_ms=effect->replay.length;
	mutex_unlock(&h->lock);
	return 0;
}

int qcom_hv_hap_playback(input_dev*dev,unsigned effect_id,int value){
	qcom_hv_haptics*h=dev?dev->driver_data:NULL;
	int r;
	if(!h||effect_id>=HV_HAP_EFFECTS|| (value!=0&&value!=1))return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	if(value)r=hv_start_locked(h);
	else if(h->playing)r=hv_stop_locked(h);
	else r=0;
	mutex_unlock(&h->lock);
	return r;
}

static int hv_worker(void*argument){
	qcom_hv_haptics*h=argument;
	for(;;){
		int r=wait_for_completion_handoff_timeout(&h->wake,10);
		if(r&&r!=ETIMEDOUT)continue;
		mutex_lock_uninterruptible(&h->lock);
		if(h->quiescing){
			r=h->playing?hv_stop_locked(h):0;
			mutex_unlock(&h->lock);
			if(!r)break;
			/* Keep the worker alive so a lost stop can be retried. */
			task_msleep(HV_HAP_STOP_POLL_MS);
			continue;
		}
		if(h->playing)(void)qcom_hv_hap_step(h,timer_read_milliseconds());
		mutex_unlock(&h->lock);
	}
	return 0;
}

static int qcom_hv_hap_remove(device*dev){
	qcom_hv_haptics*h=dev?dev->data:NULL;
	int r=0;
	if(!h)return EINVAL;
	if((r=qcom_hv_hap_quiesce(h))!=0)
		return r;
	if(h->worker_started){
		do{r=task_join(h->worker,NULL);}while(r==EINTR);
		if(r)return r;
		h->worker_started=false;
	}else if(h->worker){
		task_free(h->worker);
		h->worker=NULL;
	}
	if(h->notifier_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,
			qcom_hv_hap_reboot,h);
		if(r)return r;
		h->notifier_registered=false;
	}
	if(h->registered){
		int unregister=input_unregister_device(&h->input);
		if(unregister)return unregister;
		h->registered=false;
	}else input_ff_destroy(&h->input);
	return 0;
}

static int qcom_hv_hap_probe(device*dev){
	qcom_hv_haptics*h=dev?dev->data:NULL;
	const qcom_spmi_pmic*pmic;
	irq_type type;
	unsigned irq;
	int r;
	if(!h||!dev)return EINVAL;
	memzero(h,sizeof(*h));
	h->dev=dev;
	if((r=qcom_hv_hap_parse(&dev->of,&h->config)))return r;
	if(!(pmic=qcom_pmic_get(dev)))return EPROBE_DEFER;
	if(!pmic->valid)return ENODEV;
	if((r=spmi_device_init_at(dev,&h->cfg,h->config.cfg))||
		(r=spmi_device_init_at(dev,&h->ptn,h->config.ptn)))return r;
	if(h->config.has_hbst&&(r=spmi_device_init_at(dev,&h->hbst,
		h->config.hbst)))return r;
	/* Resolve the named line for binding validation, but DIRECT never requests it. */
	int irq_index=fdt_stringlist_search(of_node_get_fdt(&dev->of),
		dev->of.node,"interrupt-names","fifo-empty");
	if(irq_index<0||(r=of_irq_get(&dev->of,irq_index,&irq,&type)))return r?:EINVAL;
	if((r=qcom_hv_hap_validate_module(h)))return r;
	mutex_init(&h->lock,"qcom-hv-haptics");
	completion_init(&h->wake,"qcom-hv-haptics");
	h->input.name = "Qualcomm HAP530 haptics";
	h->input.phys = "input/haptics";
	h->input.dev = dev;
	h->input.driver_data = h;
	h->input.evdev_mode = 0600;
	h->input.id.bustype = BUS_HOST;
	if((r=input_set_capability(&h->input,EV_FF,FF_RUMBLE))||
		(r=input_ff_create(&h->input,HV_HAP_EFFECTS)))goto fail;
	h->input.ff->upload=qcom_hv_hap_upload;
	h->input.ff->playback=qcom_hv_hap_playback;
	h->worker=task_create_kernel_ex("qcom-hv-haptics",hv_worker,h,
		TASK_PRIORITY_DEFAULT,false);
	if(!h->worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(h->worker)))goto fail;
	h->worker_started=true;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,
		qcom_hv_hap_reboot,h))!=0)goto fail;
	h->notifier_registered=true;
	if((r=input_register_device(&h->input)))goto fail;
	h->registered=true;
	return 0;
fail:
	(void)qcom_hv_hap_remove(dev);
	return r;
}

static of_match qcom_hv_hap_matches[]={
	{"qcom,pmih0108-haptics",NULL},{"qcom,hv-haptics",NULL},{NULL,NULL},
};
static driver qcom_hv_hap_driver={
	.id="qcom-hv-haptics",.name="Qualcomm HAP530 HV haptics",.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_hv_haptics),.probe=qcom_hv_hap_probe,
	.remove=qcom_hv_hap_remove,.of=qcom_hv_hap_matches,
};
REGISTER_DRIVER(qcom_hv_hap_driver);
