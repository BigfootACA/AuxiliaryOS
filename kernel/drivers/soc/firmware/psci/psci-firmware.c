#include<kernel/soc/firmware/psci-dt.h>
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"psci-firmware.h"
#include<kernel/firmware/acpi-input.h>

#if defined(__aarch64__)
void arm64_psci_suspend_resume(void){
	/* No CPU context restore exists in this tree; fail closed if firmware enters. */
	kern_reboot_suspend_result(ENOTSUP);
	cpu_freeze();
}

static void*psci_suspend_entry(void){
	uintn_t physical=mm_virt_to_phys((uintn_t)arm64_psci_suspend_entry);
	return physical==UINTN_MAX?NULL:(void*)physical;
}
#endif

static void psci_reboot(kern_reboot_notify_data*d){
	psci_ctx*ctx=d->data;
	const char*type=NULL;
	psci_ret(*method)(psci_ctx *psci)=NULL;
	if(d->mode==REBOOT_SUSPEND&&!ctx->feat_sys_suspend){
		kern_reboot_suspend_result(ENOTSUP);
		return;
	}
	if(ctx->real_version>=PSCI_VERSION(1,1))switch(d->mode){
		case REBOOT_REBOOT_WARM:method=psci_sys_warm_reset;type="warm reboot";break;
		case REBOOT_REBOOT_COLD:method=psci_sys_cold_reset;type="cold reboot";break;
		case REBOOT_POWER_OFF:method=psci_sys_power_off;type="power off";break;
		case REBOOT_SUSPEND:
			if(ctx->feat_sys_suspend){
				psci_ret ret;
				dev_debug(ctx->dev,"send psci system suspend request...");
				ret=psci_sys_suspend(ctx,
#if defined(__aarch64__)
					psci_suspend_entry(),0
#else
					NULL,0
#endif
				);
				if(ret!=PSCI_RET_SUCCESS){
					kern_reboot_suspend_result(psci_ret_to_errno(ret,ENOTSUP));
					dev_warn(ctx->dev,"psci system suspend failed");
				}
				return;
			}
			kern_reboot_suspend_result(ENOTSUP);
		break;
		default:break;
	}else if(ctx->real_version>=PSCI_VERSION(0,2))switch(d->mode){
		case REBOOT_REBOOT_WARM:method=psci_sys_cold_reset;type="reboot";break;
		case REBOOT_REBOOT_COLD:method=psci_sys_cold_reset;type="reboot";break;
		case REBOOT_POWER_OFF:method=psci_sys_power_off;type="power off";break;
		case REBOOT_SUSPEND:
			if(ctx->feat_sys_suspend){
				psci_ret ret;
				dev_debug(ctx->dev,"send psci system suspend request...");
				ret=psci_sys_suspend(ctx,
#if defined(__aarch64__)
					psci_suspend_entry(),0
#else
					NULL,0
#endif
				);
				if(ret!=PSCI_RET_SUCCESS){
					kern_reboot_suspend_result(psci_ret_to_errno(ret,ENOTSUP));
					dev_warn(ctx->dev,"psci system suspend failed");
				}
				return;
			}
			kern_reboot_suspend_result(ENOTSUP);
		break;
		default:break;
	}
	if(!method||!type)return;
	dev_debug(ctx->dev,"send psci %s request...",type);
	psci_ret ret=method(ctx);
	if(ret!=psci_ret_success&&method==psci_sys_warm_reset){
		dev_warn(ctx->dev,"psci warm reboot failed: %s (%d), trying cold reboot",psci_ret_to_string(ret,"unknown"),(int)ret);
		method=psci_sys_cold_reset,type="cold reboot";
		ret=method(ctx);
	}
	if(ret!=psci_ret_success)dev_warn(
		ctx->dev,"psci %s failed: %s",
		type,psci_ret_to_string(ret,"unknown")
	);
	else sleep(1);
}

static int psci_probe_device_tree(psci_ctx*ctx){
	char*str;
	if(unlikely(!ctx||!ctx->dev||!device_get_fdt_locked(ctx->dev)))RET(EINVAL);
	of_node*node=&ctx->dev->of;
	of_read_u32(node,"cpu_suspend",&ctx->func_ids.cpu_suspend);
	of_read_u32(node,"cpu_off",&ctx->func_ids.cpu_off);
	of_read_u32(node,"cpu_on",&ctx->func_ids.cpu_on);
	of_read_u32(node,"migrate",&ctx->func_ids.migrate);
	if((str=of_read_string(node,"method",NULL))){
		bool ret=arm_short_string_to_call_method(&ctx->method,str);
		if(!ret)dev_warn(ctx->dev,"invalid value %s for method",str);
		free(str);
		if((str=(char*)arm_call_method_to_string(ctx->method,NULL)))
			dev_info(ctx->dev,"using %s convention",str);
	}else e_dev_err(EINVAL,ctx->dev,"no method property");
	if(node->match)ctx->version=node->match->data;
	RET(0);
}

static int psci_probe(device*dev){
	int r;
	psci_ctx*ctx;
	if(unlikely(!dev||!dev->driver||!(ctx=dev->data)))RET(EINVAL);
	ctx->dev=dev;
	if(likely(device_get_fdt_locked(dev)))
		r=psci_probe_device_tree(ctx);
	else if(dev->acpi){
		bool compliant=false,use_hvc=false;
		if((r=acpi_psci_config(&compliant,&use_hvc))!=0)return r;
		if(!compliant)return ENOTSUP;
		ctx->method=use_hvc?arm_call_method_hvc:arm_call_method_smc;
		ctx->version=&psci_0_2;
		dev_info(dev,"using %s convention from ACPI",use_hvc?"HVC":"SMC");
		r=0;
	}else r=ENODEV;
	if(unlikely(r!=0))return r;
	if(unlikely(!ctx->version))RET(ENOTSUP);
	switch(ctx->method){
		case arm_call_method_smc:case arm_call_method_hvc:break;
		default:e_dev_err(EINVAL,dev,"invalid method");return EINVAL;
	}
	if(likely(ctx->version->ver_str))
		dev_info(dev,"call with psci %s interface",ctx->version->ver_str);
	ctx->real_version=psci_get_version(ctx);
	if(dev->acpi&&ctx->real_version>=PSCI_VERSION(1,0))ctx->version=&psci_1_0;
	dev_info(
		dev,"found psci v%d.%d firmware",
		PSCI_VERSION_MAJOR(ctx->real_version),
		PSCI_VERSION_MINOR(ctx->real_version)
	);
	if(likely(ctx->version->init))
		if((r=ctx->version->init(ctx))!=0)return r;
	if((r=kern_reboot_notify_register(
		REBOOT_PRIO_FIRMWARE,
		psci_reboot,ctx
	))!=0)return r;
	r = psci_domains_create(ctx);
	if (r)
		dev_warn(dev, "optional PSCI power domains unavailable: %s", strerror(r));
	RET(0);
}

#endif
static of_match psci_of_match[]={
	OF_MATCH("arm,psci",&psci_0_1),
	OF_MATCH("arm,psci-0.1",&psci_0_1),
#define PSCI_DEVICE_MATCH(name,version) OF_MATCH(name,&version),
	PSCI_RESET_DT_MATCHES(PSCI_DEVICE_MATCH)
#undef PSCI_DEVICE_MATCH
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(psci_acpi,psci_of_match,false);
#else
extern const struct driver_acpi_ops psci_acpi;

static struct driver psci={
	.acpi      = &psci_acpi,
	.id        = "arm-psci",
	.name      = "ARM Power State Coordination Interface (PSCI)",
	.type      = DRIVER_GENERIC,
	.probe     = psci_probe,
	.data_size = sizeof(struct psci_ctx),
	.of        = psci_of_match,
};

REGISTER_DRIVER(psci);
#endif
