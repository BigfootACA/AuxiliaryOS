/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include"scm-state.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/cmdline.h>
#include<smccc.h>
#include<kernel/soc/watchdog.h>
#include"tzmem.h"

int qcom_scm_get_clocks(qcom_scm_state*scm){
	static const char*const names[]={"core","iface","bus"};
	fdt tree=device_get_fdt(scm->dev);
	unsigned acquired=0;
	int count,r;
	if(!tree||!fdt_getprop(tree,scm->dev->of.node,"clocks",NULL))return 0;
	count=of_count_phandle_with_args(&scm->dev->of,"clocks","#clock-cells");
	if(count<0)return EINVAL;
	if(count>(int)ARRAY_SIZE(names))return E2BIG;
	for(unsigned index=0;index<ARRAY_SIZE(names);index++){
		errno=0;
		scm->clocks[index]=clk_get_optional(scm->dev,names[index]);
		if(!scm->clocks[index]){
			if(errno){
				r=errno;
				goto fail;
			}
			continue;
		}
		acquired++;
	}
	if(acquired!=(unsigned)count){
		r=EINVAL;
		goto fail;
	}
	return 0;
fail:
	for(unsigned index=0;index<ARRAY_SIZE(scm->clocks);index++){
		clk_put(scm->clocks[index]);
		scm->clocks[index]=NULL;
	}
	return r;
}

void qcom_scm_put_clocks(qcom_scm_state*scm){
	for(unsigned index=0;index<ARRAY_SIZE(scm->clocks);index++){
		clk_put(scm->clocks[index]);
		scm->clocks[index]=NULL;
	}
}

static int qcom_scm_pas_reset(qcom_scm_state*scm,bool asserted){
	qcom_scm_state*active;
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PIL,
		.cmd=QCOM_SCM_PIL_PAS_MSS_RESET,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	active=qcom_scm_state_acquire(true);
	if(active!=scm){
		if(active)qcom_scm_state_release(active);
		return ENODEV;
	}
	desc.args[0]=asserted;
	desc.args[1]=0;
	r=qcom_scm_call_state(scm,&desc,&result,false,true);
	if(!r)r=qcom_scm_result_status(result.result[0]);
	qcom_scm_state_release(scm);
	return r;
}

static int qcom_scm_reset_assert(reset_controller*controller,uint32_t id){
	if(id)return EINVAL;
	return qcom_scm_pas_reset(controller->private,true);
}

static int qcom_scm_reset_deassert(reset_controller*controller,uint32_t id){
	if(id)return EINVAL;
	return qcom_scm_pas_reset(controller->private,false);
}

static const reset_controller_ops qcom_scm_reset_ops={
	.assert_reset=qcom_scm_reset_assert,
	.deassert_reset=qcom_scm_reset_deassert,
};

static int qcom_scm_cleanup(qcom_scm_state*scm,bool preserve_on_error){
	int first_error=0,r;
	(void)preserve_on_error;
	qcom_scm_state_quiesce(scm);
	r=qcom_tzmem_scm_can_release(scm,scm->ext_pool?1U:0U);
	if(r)return r;
	r=qcom_scm_release_ext_pool(scm);
	if(r)return r;
	r=qcom_scm_release_tzmem_pool(scm);
	if(r)return r;
	if(scm->panic_registered){
		r=kern_panic_notify_unregister(qcom_scm_panic,scm);
		if(r&&r!=ENOENT){
			return r;
		}else scm->panic_registered=false;
	}
	if(scm->reboot_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_PRE,qcom_scm_reboot,scm);
		if(r&&r!=ENOENT){
			return r;
		}else scm->reboot_registered=false;
	}
	if(scm->reset_registered){
		r=reset_controller_unregister(&scm->reset);
		if(r&&r!=ENOENT){
			return r;
		}else scm->reset_registered=false;
	}
	if((r=qcom_scm_release_waitq(scm))!=0){
		return r;
	}
	if(scm->path){
		if(unlikely(scm->bw_users))dev_warning(scm->dev,"releasing SCM interconnect with %u users",scm->bw_users);
		scm->bw_users=0;
		icc_put(scm->path);
		scm->path=NULL;
	}
	qcom_scm_put_clocks(scm);
	qcom_scm_state_unpublish(scm);
	return first_error;
}

/*
 * qcom_scm.handoff_release=1 (default 0: the handoff leaves SCM as it is).
 * The next OS sets up TZ shared memory and the wait queue itself; the SHM
 * bridges this boot registered would still point at pages it reuses. With
 * the option, the SCM handoff stop deletes them and frees the wait-queue IRQ.
 */
static bool handoff_release;
REGISTER_CMDLINE(qcom_scm_handoff_release){
	.key="qcom_scm.handoff_release=",.type=cmd_cb_bool,
	.target.boolean=&handoff_release,.val_len=sizeof(handoff_release),
};

int qcom_scm_handoff_release_state(qcom_scm_state*scm){
	unsigned bridges=0,before;
	size_t held=0;
	bool pool_released=false;
	int r;
	if(unlikely(!scm))return EINVAL;
	if(scm->handoff_retained){
		dev_warning(scm->dev,"handoff release skipped: %s retained a TZ context; SCM state kept",scm->handoff_retained);
		return 0;
	}
	r=qcom_scm_state_close_for_handoff(scm);
	if(r==EBUSY){
		dev_error(scm->dev,"handoff release: a call is parked on a TZ wait queue; not tearing down under it");
		return EBUSY;
	}
	if(r){
		dev_warning(scm->dev,"handoff release skipped: SCM still in use; state kept");
		return 0;
	}
	before=qcom_tzmem_scm_bridges(scm,&held);
	if((r=qcom_tzmem_scm_can_release(scm,scm->ext_pool?1U:0U))!=0)
		dev_warning(scm->dev,"keeping the TZ memory pool: %u external pool(s), %zu allocation(s) still held",
			qcom_tzmem_state_external_count(scm),held);
	else if((r=qcom_scm_release_ext_pool(scm))!=0||(r=qcom_scm_release_tzmem_pool(scm))!=0)
		dev_warning(scm->dev,"keeping the TZ memory pool: release failed: %s",strerror(r));
	else pool_released=true,bridges=before;
	if((r=qcom_scm_release_waitq(scm))!=0)
		dev_warning(scm->dev,"wait-queue IRQ kept: %s",strerror(r));
	dev_info(scm->dev,"handoff release: %u SHM bridge(s) deleted, TZ memory pool %s, wait-queue IRQ %s",
		bridges,pool_released?"released":"kept",scm->waitq?"kept":"released");
	return 0;
}

bool qcom_scm_handoff_release_enabled(void){
	return handoff_release;
}

static int qcom_scm_handoff_stop(device*dev){
	return qcom_scm_handoff_release_state(dev?dev->data:NULL);
}

static int qcom_scm_probe(device*dev){
	qcom_scm_state*scm;
	bool fallback;
	fdt tree;
	int r;
	if(unlikely(!dev||!(scm=dev->data)))return EINVAL;
	fallback=!strcmp(dev->id,"qcom-scm-fallback");
	memzero(scm,sizeof(*scm));
	scm->dev=dev;
	scm->waitq_irq=IRQ_SPURIOUS;
	scm->ext_pool_dma=UINT64_MAX;
	completion_init(&scm->idle,"qcom-scm-idle");
	spinlock_init(&scm->ext_lock);
	spinlock_init(&scm->tzmem_lock);
	mutex_init(&scm->bw_lock,"qcom-scm-bw");
	if((r=qcom_scm_state_publish(scm))!=0)return r;
	tree=device_get_fdt(dev);
	if(tree&&fdt_getprop(tree,dev->of.node,"interconnects",NULL)){
		scm->path=icc_get(dev,NULL);
		if(!scm->path){
			r=errno?:ENODEV;
			goto fail;
		}
	}
	if((r=qcom_scm_get_clocks(scm))!=0)goto fail;
	if(scm->clocks[0]&&(r=clk_set_rate(scm->clocks[0],INT_MAX))!=0)goto fail;
	if((r=qcom_scm_probe_convention(scm))!=0)goto fail;
	if((r=qcom_scm_setup_tzmem_pool(scm))!=0)goto fail;
	if((r=qcom_scm_setup_ext_pool(scm))!=0)goto fail;
	if((r=qcom_scm_find_dload_address(scm))!=0){
		scm->dload_dt_error=r;
		dev_error(dev,"invalid qcom,dload-mode resource: %s\n",strerror(r));
	}
	if((r=qcom_scm_setup_waitq(scm))!=0)goto fail;
	if(!fallback){
		scm->reset=(reset_controller){
			.dev=dev,
			.of_fdt=of_node_get_fdt(&dev->of),
			.of_node=dev->of.node,
			.of_node_valid=true,
			.ops=&qcom_scm_reset_ops,
			.count=1,
			.private=scm,
		};
		if((r=reset_controller_register(&scm->reset))!=0)goto fail;
		scm->reset_registered=true;
	}
	if(scm->dload_dt_error)
		scm->dload_service_available=false;
	else scm->dload_service_available=qcom_scm_is_call_available_state(scm,
		QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_DLOAD_MODE);
	dev_info(
		dev,
		"Qualcomm SCM%s using %s convention%s",
		fallback?" fallback":"",
		scm->convention==QCOM_SCM_CONVENTION_ARM_64?"ARM64":scm->convention==QCOM_SCM_CONVENTION_ARM_32?"ARM32":"legacy",
		scm->irq_registered?" with wait-queue IRQ":""
	);
	/*
	 * With handoff_release the stop runs in the IOMMU phase, after every
	 * producer (include/kernel/core/device-handoff.h): PAS remoteprocs, UFS
	 * ICE, rmtfs and FastRPC register as producers and may still call SCM
	 * while they stop. Without it, the stop is empty as before.
	 */
	if(handoff_release)r=device_dma_handoff_register_translator(&scm->handoff,dev,qcom_scm_handoff_stop);
	else r=device_dma_handoff_register(&scm->handoff,dev,NULL);
	if(r)goto fail;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,qcom_scm_reboot,scm))==0){
		scm->reboot_registered=true;
		qcom_scm_early_release();
	}else dev_error(dev,"failed to register reboot notifier: %s",strerror(r));
	qcom_scm_probe_download_mode(scm,cmdline_get(),NULL);
#ifndef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(scm->dload_address&&scm->dload_panic_mode){
		if((r=kern_panic_notify_register(qcom_scm_panic,scm))==0)
			scm->panic_registered=true;
		else dev_warning(dev,"failed to register panic notifier: %s",strerror(r));
	}
#endif
	qcom_scm_state_set_ready(scm,true);
	/* As Linux qcom_scm_probe(): the hypervisor watchdog has no DT node of its own. */
	if(!fallback&&(r=gunyah_watchdog_register(dev))!=0&&r!=ENODEV)
		dev_warning(dev,"Gunyah watchdog unavailable: %s",strerror(r));
	return 0;
fail:
	if(qcom_scm_cleanup(scm,false)!=0)dev->remove_pending=true;
	return r;
}

static int qcom_scm_remove(device*dev){
	qcom_scm_state*scm;
	bool reset_removed=false;
	int register_r,r;
	if(unlikely(!dev||!(scm=dev->data)))return EINVAL;
	if(scm->handoff.dev&&(r=device_dma_handoff_unregister(&scm->handoff))!=0)return r;
	qcom_scm_shutdown_state(scm,NULL);
	if(scm->reset_registered){
		if((r=reset_controller_unregister(&scm->reset))!=0)return r;
		scm->reset_registered=false;
		reset_removed=true;
	}
	r=qcom_scm_cleanup(scm,true);
	if(!r)return 0;
	if(reset_removed){
		register_r=reset_controller_register(&scm->reset);
		if(!register_r)scm->reset_registered=true;
		else dev_error(dev,"failed to restore PAS reset provider: %s",strerror(register_r));
	}
	qcom_scm_state_resume(scm);
	return r;
}

#endif
static of_match qcom_scm_matches[]={
	{"qcom,scm-apq8064",NULL},
	{"qcom,scm-apq8084",NULL},
	{"qcom,scm-eliza",NULL},
	{"qcom,scm-glymur",NULL},
	{"qcom,scm-ipq4019",NULL},
	{"qcom,scm-ipq5018",NULL},
	{"qcom,scm-ipq5210",NULL},
	{"qcom,scm-ipq5332",NULL},
	{"qcom,scm-ipq5424",NULL},
	{"qcom,scm-ipq6018",NULL},
	{"qcom,scm-ipq806x",NULL},
	{"qcom,scm-ipq8074",NULL},
	{"qcom,scm-ipq9574",NULL},
	{"qcom,scm-ipq9650",NULL},
	{"qcom,scm-kaanapali",NULL},
	{"qcom,scm-mdm9607",NULL},
	{"qcom,scm-milos",NULL},
	{"qcom,scm-msm8226",NULL},
	{"qcom,scm-msm8660",NULL},
	{"qcom,scm-msm8916",NULL},
	{"qcom,scm-msm8937",NULL},
	{"qcom,scm-msm8953",NULL},
	{"qcom,scm-msm8960",NULL},
	{"qcom,scm-msm8974",NULL},
	{"qcom,scm-msm8976",NULL},
	{"qcom,scm-msm8994",NULL},
	{"qcom,scm-msm8996",NULL},
	{"qcom,scm-msm8998",NULL},
	{"qcom,scm-qcm2290",NULL},
	{"qcom,scm-qcs615",NULL},
	{"qcom,scm-qcs8300",NULL},
	{"qcom,scm-qdu1000",NULL},
	{"qcom,scm-sa8255p",NULL},
	{"qcom,scm-sa8775p",NULL},
	{"qcom,scm-sar2130p",NULL},
	{"qcom,scm-sc7180",NULL},
	{"qcom,scm-sc7280",NULL},
	{"qcom,scm-sc8180x",NULL},
	{"qcom,scm-sc8280xp",NULL},
	{"qcom,scm-sdm670",NULL},
	{"qcom,scm-sdm845",NULL},
	{"qcom,scm-sdx55",NULL},
	{"qcom,scm-sdx65",NULL},
	{"qcom,scm-sdx75",NULL},
	{"qcom,scm-sm6115",NULL},
	{"qcom,scm-sm6125",NULL},
	{"qcom,scm-sm6350",NULL},
	{"qcom,scm-sm6375",NULL},
	{"qcom,scm-sm7150",NULL},
	{"qcom,scm-sm8150",NULL},
	{"qcom,scm-sm8250",NULL},
	{"qcom,scm-sm8350",NULL},
	{"qcom,scm-sm8450",NULL},
	{"qcom,scm-sm8550",NULL},
	{"qcom,scm-sm8650",NULL},
	{"qcom,scm-sm8750",NULL},
	{"qcom,scm-qcs404",NULL},
	{"qcom,scm-x1e80100",NULL},
	{"qcom,scm",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_scm_acpi,qcom_scm_matches,false);
#else
extern const struct driver_acpi_ops qcom_scm_acpi;

static driver qcom_scm_driver={
	.acpi=&qcom_scm_acpi,
	.id="qcom-scm",
	.name="Qualcomm Secure Channel Manager",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_scm_state),
	.probe=qcom_scm_probe,
	.remove=qcom_scm_remove,
	.of=qcom_scm_matches,
};

REGISTER_DRIVER(qcom_scm_driver);

static bool qcom_scm_real_node_present(fdt tree){
	const char*compatible;
	int count,length;
	if(!tree)return false;
	for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		if(!fdt_is_enabled(tree,node))continue;
		count=fdt_stringlist_count(tree,node,"compatible");
		for(int index=0;index<count;index++){
			compatible=fdt_stringlist_get(tree,node,"compatible",index,&length);
			if(!compatible)continue;
			if((length==8&&!strncmp(compatible,"qcom,scm",8))||(length>9&&!strncmp(compatible,"qcom,scm-",9)))return true;
		}
	}
	return false;
}

static void qcom_scm_fallback_init(void){
	of_node node;
	device*dev;
	fdt tree;
	int firmware,root,r;
	if(!drv_system||(tree=device_get_fdt(drv_system))==NULL)return;
	if(fdt_node_check_compatible(tree,0,"qcom,sdm845")!=0||qcom_scm_real_node_present(tree))return;
	if((root=of_path_offset(tree,"/"))<0||(firmware=of_path_offset(tree,"/firmware"))<0)return;
	if(device_find_by_node(tree,firmware))return;
	if(!(dev=device_create_by_driver(&qcom_scm_driver))){
		log_warn("create SDM845 SCM fallback failed: %s",strerr);
		return;
	}
	strlcpy(dev->id,"qcom-scm-fallback",sizeof(dev->id));
	node=(of_node){.fdt=drv_system->of.fdt,.node=firmware};
	if((r=device_fill_of_node_with_parent(dev,&node,root))==0)r=device_register(drv_system,dev);
	if(!r){
		log_info("qcom-scm: registered SDM845 fallback on /firmware");
		return;
	}
	log_warn("register SDM845 SCM fallback failed: %s",strerror(r));
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

KERNEL_CONSTRUCTOR(qcom_scm_fallback_init);
#endif
