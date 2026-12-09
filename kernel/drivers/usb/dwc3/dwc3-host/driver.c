#define TAG "dwc3-host"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"dwc3-host.h"
#include <kernel/core/cmdline.h>
#include <kernel/task/handoff.h>

static bool dwc3_role_test_enabled;

REGISTER_CMDLINE(dwc3_role_test) {
	.key = "dwc3_role_test", .type = cmd_cb_bool,
	.target.ptr = &dwc3_role_test_enabled, .val_len = sizeof(dwc3_role_test_enabled),
};

static int dwc3_test_roles(void *argument)
{
	static const usb_role roles[] = {
		USB_ROLE_NONE, USB_ROLE_HOST, USB_ROLE_NONE, USB_ROLE_DEVICE,
	};
	struct usb_role_switch *sw = argument;
	usb_role original = usb_role_switch_get_role(sw);
	unsigned int checks = 0, transitions = 0;
	int r = 0, restore;

	for (unsigned int i = 0; i < ARRAY_SIZE(roles); i++) {
		r = usb_role_switch_set_role(sw, roles[i]);
		checks++;
		if (!r && usb_role_switch_get_role(sw) != roles[i])
			r = EIO;
		if (r)
			break;
		transitions++;
		/* Repeating a request must preserve the same active role. */
		r = usb_role_switch_set_role(sw, roles[i]);
		checks++;
		if (!r && usb_role_switch_get_role(sw) != roles[i])
			r = EIO;
		if (r)
			break;
	}
	restore = usb_role_switch_set_role(sw, original);
	checks++;
	if (!restore && usb_role_switch_get_role(sw) != original)
		restore = EIO;
	if (restore)
		r = restore;
	log_debug("DWC3 dual-role hardware test: %u transitions, %u checks, status %d",
		 transitions, checks, r);
	usb_role_switch_put(sw);
	return r;
}

static int dwc3_start_role_test(struct device *dev)
{
	struct usb_role_switch *sw;
	struct task *worker;
	int r;

	/* Boot workers run after sched_start(), when teardown can join them. */
	if (sched_is_enabled())
		return ENOTSUP;
	sw = usb_role_switch_get(dev);
	if (!sw)
		return errno ? errno : ENODEV;
	worker = task_create_kernel("dwc3-role-test", dwc3_test_roles, sw);
	if (!worker) {
		r = errno ? errno : ENOMEM;
		goto put_switch;
	}
	r = task_start(worker);
	if (!r)
		return 0;
	task_free(worker);
put_switch:
	usb_role_switch_put(sw);
	return r;
}

static device*dwc3_legacy_extcon_source(device*dev){
	if(!dev)return NULL;
	if(dwc3_of_bool(dev,"extcon"))return dev;
	if(dev->parent&&dwc3_of_bool(dev->parent,"extcon"))return dev->parent;
	return NULL;
}

static int dwc3_role_set(usb_role_switch*sw,usb_role role){
	return dwc3_apply_role(usb_role_switch_get_drvdata(sw),role);
}

static usb_role dwc3_role_get(usb_role_switch*sw){
	dwc3_host*host=usb_role_switch_get_drvdata(sw);
	usb_role role=USB_ROLE_NONE;
	if(!host)return role;
	if(mutex_lock_uninterruptible(&host->role_lock)!=0)return role;
	role=host->current_role;
	mutex_unlock(&host->role_lock);
	return role;
}

static int dwc3_connector_worker(void*arg){
	dwc3_host*host=arg;
	if(!host)return EINVAL;
	while(!__atomic_load_n(&host->role_stopping,__ATOMIC_ACQUIRE)){
		if(!host->connector_switch&&host->legacy_extcon){
			device*source=dwc3_legacy_extcon_source(host->dev);
			errno=0;
			if(source)host->connector_switch=usb_role_switch_get(source);
			errno=0;
		}
		if(host->connector_switch){
			usb_role role=usb_role_switch_get_role(host->connector_switch);
			int r=dwc3_apply_role(host,role);
			if(r&&r!=ENODEV&&r!=EINTR&&!__atomic_load_n(&host->role_stopping,__ATOMIC_ACQUIRE))
				dev_warn(host->dev,"failed to follow Type-C role %s: %s",usb_role_string(role),strerror(r));
		}else if(dwc3_has_orientation_phy(host)){
			int r=dwc3_refresh_orientation(host);
			if(r&&r!=ENODEV&&r!=EINTR&&!__atomic_load_n(&host->role_stopping,__ATOMIC_ACQUIRE))
				dev_warn(host->dev,"failed to reconnect after Type-C orientation change: %s",strerror(r));
		}
		if(!__atomic_load_n(&host->role_stopping,__ATOMIC_ACQUIRE))
			(void)sched_handoff_wait(&host->role_wait,NULL,NULL,100);
	}
	return 0;
}

int dwc3_start_connector_monitor(dwc3_host*host){
	int r;
	if(!host||(!host->connector_switch&&!host->legacy_extcon&&!dwc3_has_orientation_phy(host)))return 0;
	__atomic_store_n(&host->role_stopping,false,__ATOMIC_RELEASE);
	host->role_task=task_create_kernel_ex("dwc3-typec-role",dwc3_connector_worker,host,TASK_PRIORITY_DEFAULT,false);
	if(!host->role_task)return errno?:ENOMEM;
	if((r=task_start(host->role_task))!=0){
		task_free(host->role_task);
		host->role_task=NULL;
		return r;
	}
	return 0;
}

int dwc3_stop_connector_monitor(dwc3_host*host){
	task*worker;
	int r;
	if(!host||(worker=host->role_task)==NULL)return 0;
	__atomic_store_n(&host->role_stopping,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&host->role_wait);
	do{
		r=task_join(worker,NULL);
	}while(r==EINTR);
	if(!r)host->role_task=NULL;
	return r;
}

int dwc3_get_initial_role(
	device*dev,uint32_t hwparams0,bool have_hwparams,
	usb_role*role,bool*dynamic,bool*legacy_extcon
){
	char*mode,*default_mode;
	bool role_switch,extcon,explicit_mode;
	uint32_t hw_mode;
	if(unlikely(!dev||!role||!dynamic||!legacy_extcon))RET(EINVAL);
	*role=USB_ROLE_DEVICE;
	*dynamic=false;
	*legacy_extcon=false;
	explicit_mode=false;
	extcon=false;
	role_switch=dwc3_of_bool(dev,"usb-role-switch");
	mode=of_read_string(&dev->of,"dr_mode",NULL);
	if(mode&&!strcmp(mode,"host")){
		*role=USB_ROLE_HOST;
		explicit_mode=true;
	}else if(mode&&!strcmp(mode,"peripheral")){
		*role=USB_ROLE_DEVICE;
		explicit_mode=true;
	}
	/* Linux turns a missing or unrecognized dr_mode into OTG and only a
	 * role switch or extcon keeps that dual-role state dynamic. */
	if(!explicit_mode){
		extcon=!role_switch&&dwc3_legacy_extcon_source(dev)!=NULL;
		*dynamic=role_switch||extcon;
		*legacy_extcon=extcon;
		if(role_switch){
			default_mode=of_read_string(&dev->of,"role-switch-default-mode",NULL);
			if(default_mode&&!strcmp(default_mode,"host"))
				*role=USB_ROLE_HOST;
			free(default_mode);
		}
	}
	free(mode);
	if(have_hwparams){
		hw_mode=hwparams0&DWC3_GHWPARAMS0_MODE_MASK;
		/* GHWPARAMS0 reports the core capability. Linux forces the
		 * matching dr_mode, but a usb-role-switch remains the role
		 * source so the gadget side stays bindable for the initial
		 * peripheral role of an ADB-only boot. */
		if(hw_mode==DWC3_GHWPARAMS0_MODE_GADGET){
			if(explicit_mode&&*role==USB_ROLE_HOST)RET(EINVAL);
			*role=USB_ROLE_DEVICE;
		}else if(hw_mode==DWC3_GHWPARAMS0_MODE_HOST){
			if(explicit_mode&&*role==USB_ROLE_DEVICE)RET(EINVAL);
			*role=USB_ROLE_HOST;
		}
	}
	return 0;
}

static int dwc3_host_probe(device*dev){
	dwc3_host*host;
	device*connector_dev=NULL;
	device_mem*memory;
	usb_role_switch_desc role_desc;
	usb_role initial_role,requested_role;
	int requested_orientation;
	bool dynamic,legacy_extcon;
	int cleanup,r;
	log_verbose("dwc3 host probe entry");
	if(unlikely(!dev||!(memory=dev->res)||!(host=dev->data)))RET(EINVAL);
	log_verbose("dwc3 host probe state ready");
	dev_verbose(dev,"host probe: resource length 0x%zx",(size_t)memory->length);
	if(!memory->length||memory->length>SIZE_MAX||memory->base>UINTN_MAX)return ERANGE;
	if(memory->base>(uint64_t)UINTN_MAX-memory->length)return EOVERFLOW;
	if (dev->remove_pending)
		return EBUSY;
	memzero(host,sizeof(*host));
	host->dev=dev;
	host->base=(uint8_t*)(uintn_t)memory->base;
	host->length=(size_t)memory->length;
	r=qcom_dwc3_binding_parse(dev,&host->qcom_binding);
	if(r&&r!=ENODEV)return r;
	host->qcom=!r;
	if(host->qcom){
		if(!host->qcom_binding.core.base)return ENODEV;
		host->base=host->qcom_binding.core.base;
		host->length=host->qcom_binding.core.length;
	}else if(memory->next)return ERANGE;
	host->current_orientation=-1;
	mutex_init(&host->role_lock,dev->id);
	host->role_wait=(wait_queue)wait_queue_initiator("dwc3-typec-role");
	/* GHWPARAMS0 is only readable once the clocks and reset are up, so the
	 * first pass only selects the PHY mode needed to reach the register. */
	if((r=dwc3_get_initial_role(dev,0,false,&initial_role,&dynamic,&legacy_extcon))!=0)return r;
	dev_verbose(dev,"host probe: DT role %s dynamic=%u legacy-extcon=%u",
		usb_role_string(initial_role),dynamic,legacy_extcon);
	r=usb_hcd_resources_prepare_mode_ext(
		dev,
		&host->resources,
		dwc3_phy_names,
		ARRAY_SIZE(dwc3_phy_names),
		dwc3_role_phy_mode(initial_role),
		PHY_USB_ORIENTATION_UNKNOWN,
		false
	);
	dev_verbose(dev,"host probe: platform resources returned %d",r);
	if(r)return r;
	host->resources_ready=true;
	if(host->qcom){
		dev_verbose(dev,"host probe: prepare Qualcomm core");
		r=dwc3_qcom_prepare(dev,&host->resources,&host->qcom_binding);
		if(r)goto fail;
		r=qcom_dwc3_interconnect_prepare(dev,&host->interconnect);
		if(r)goto fail;
	}
	if(host->base&&host->length>=DWC3_GHWPARAMS0+sizeof(uint32_t)){
		uint32_t hwparams0=mmio_read32(host->base+DWC3_GHWPARAMS0);
		uint32_t hw_mode=hwparams0&DWC3_GHWPARAMS0_MODE_MASK;
		dev_verbose(dev,"host probe: GHWPARAMS0 %#x mode %u",hwparams0,
			hw_mode);
		if(hw_mode==DWC3_GHWPARAMS0_MODE_GADGET)host->core_role=USB_ROLE_DEVICE;
		else if(hw_mode==DWC3_GHWPARAMS0_MODE_HOST)host->core_role=USB_ROLE_HOST;
		if((r=dwc3_get_initial_role(dev,hwparams0,true,&initial_role,&dynamic,&legacy_extcon))!=0)goto fail;
		dev_verbose(dev,"host probe: initial role %s dynamic=%u legacy-extcon=%u",
			usb_role_string(initial_role),dynamic,legacy_extcon);
	}
	host->legacy_extcon=legacy_extcon;
	if(legacy_extcon)connector_dev=dwc3_legacy_extcon_source(dev);
	if(connector_dev){
		errno=0;
		host->connector_switch=usb_role_switch_get(connector_dev);
		if(!host->connector_switch){
			r=errno?:EPROBE_DEFER;
			if(r==EPROBE_DEFER){
				of_phandle_args source;

				if(!of_parse_phandle_with_fixed_args(
					&connector_dev->of,"extcon",0,0,&source
				))
					device_defer_supplier(dev,&source.node,"extcon");
			}
			goto fail;
		}
		errno=0;
	}
	requested_role=host->connector_switch?
		usb_role_switch_get_role(host->connector_switch):initial_role;
	requested_role=dwc3_clamp_role(host->core_role,requested_role);
	requested_orientation=host->connector_switch?
		usb_role_switch_get_orientation(host->connector_switch):-1;
	dev_verbose(dev,"host probe: requested role %s",usb_role_string(requested_role));
	if((r=usb_hcd_resources_set_mode_ext(
		&host->resources,dwc3_role_phy_mode(requested_role),
		dwc3_phy_orientation_submode(requested_orientation)
	))!=0)goto fail;
	dev_verbose(dev,"host probe: prepare DWC3 core");
	r=dwc3_prepare_core(dev,host->base,host->length,requested_role);
	if(r)goto fail;
	host->core_ready = true;
	host->role_dirty=true;
	if((r=dwc3_host_debug_yield_register(host))!=0)goto fail;
	/* A host-only core never runs the gadget side, even when a role
	 * switch keeps the port dynamic. */
	if((dynamic&&host->core_role!=USB_ROLE_HOST)||
	   initial_role==USB_ROLE_DEVICE){
		host->gadget=dwc3_gadget_create(dev,host->base,host->length);
		if(!host->gadget){
			r=errno?:EIO;
			goto fail;
		}
	}
	if((r=dwc3_apply_role(host,requested_role))!=0)goto fail;
	dev_verbose(dev,"host probe: role applied");
	if(dynamic&&!legacy_extcon){
		role_desc=(usb_role_switch_desc){
			.name=dev->id,
			.set=dwc3_role_set,
			.get=dwc3_role_get,
			.driver_data=host,
		};
		host->role_switch=usb_role_switch_register(dev,&role_desc);
		if(!host->role_switch){
			r=errno?:EIO;
			goto fail;
		}
	}
	if((r=dwc3_start_connector_monitor(host))!=0)goto fail;
	if (dwc3_role_test_enabled) {
		if (!host->role_switch) {
			r = ENOTSUP;
			goto fail;
		}
		r = dwc3_start_role_test(dev);
		if (r)
			goto fail;
	}
	if(host->xhci_active)
		dev_info(dev,"DWC3 host using xHCI %x.%02x",host->xhci.version>>8,host->xhci.version&0xff);
	else dev_info(dev,"DWC3 initialized in %s role",usb_role_string(host->current_role));
	return 0;
fail:
	if((cleanup=dwc3_stop_connector_monitor(host))!=0){
		dev->remove_pending=true;
		return cleanup;
	}
	if(host->role_switch){
		usb_role_switch_unregister(host->role_switch);
		host->role_switch=NULL;
	}
	(void)dwc3_host_debug_yield_unregister(host);
	host->removing=true;
	cleanup = host->core_ready ? dwc3_apply_role(host, USB_ROLE_NONE) : 0;
	if (cleanup) {
		dev->remove_pending=true;
		return cleanup;
	}
	if(host->gadget){
		if((cleanup=dwc3_gadget_destroy(host->gadget))!=0){
			dev->remove_pending=true;
			return cleanup;
		}
		host->gadget=NULL;
	}
	if(host->connector_switch){
		usb_role_switch_put(host->connector_switch);
		host->connector_switch=NULL;
	}
	host->core_ready = false;
	if (host->resources.dev) {
		cleanup = usb_hcd_resources_release_checked(&host->resources);
		if (cleanup) {
			dev->remove_pending = true;
			return cleanup;
		}
	}
	host->resources_ready = false;
	qcom_dwc3_interconnect_release(&host->interconnect);
	return r;
}

static int dwc3_host_remove(device*dev){
	dwc3_host*host;
	int r;
	if(unlikely(!dev||!(host=dev->data)))RET(EINVAL);
	if((r=dwc3_host_debug_yield_unregister(host))!=0)return r;
	if((r=mutex_lock_uninterruptible(&host->role_lock))!=0)return r;
	host->removing=true;
	mutex_unlock(&host->role_lock);
	if((r=dwc3_stop_connector_monitor(host))!=0)return r;
	if(host->role_switch){
		usb_role_switch_unregister(host->role_switch);
		host->role_switch=NULL;
	}
	r = host->core_ready ? dwc3_apply_role(host, USB_ROLE_NONE) : 0;
	if (r)
		return r;
	if(host->gadget){
		if((r=dwc3_gadget_destroy(host->gadget))!=0)return r;
		host->gadget=NULL;
	}
	if(host->connector_switch){
		usb_role_switch_put(host->connector_switch);
		host->connector_switch=NULL;
	}
	host->core_ready = false;
	if (host->resources.dev) {
		r = usb_hcd_resources_release_checked(&host->resources);
		if (r)
			return r;
	}
	host->resources_ready = false;
	qcom_dwc3_interconnect_release(&host->interconnect);
	return 0;
}

static bool dwc3_host_of_check(fdt tree,int node,const of_match*match){
	qcom_dwc3_node_kind kind;
	int r;
	(void)match;
	if((r=qcom_dwc3_node_classify(tree,node,&kind))==0)
		return kind==QCOM_DWC3_NODE_FLAT||kind==QCOM_DWC3_NODE_CHILD;
	if(r!=ENODEV)return false;
	return fdt_node_check_compatible(tree,node,"snps,dwc3")==0||
		fdt_node_check_compatible(tree,node,"synopsys,dwc3")==0;
}
#endif

static of_match dwc3_host_of_match[]={
	{"qcom,sm8650-dwc3",NULL},
	{"qcom,snps-dwc3",NULL},
	{"snps,dwc3",NULL},
	{"synopsys,dwc3",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(dwc3_acpi,dwc3_host_of_match,false);
#else
extern const struct driver_acpi_ops dwc3_acpi;

static driver dwc3_host_driver={
	.acpi=&dwc3_acpi,
	.id="dwc3-host",
	.name="Synopsys DWC3 host controller",
	.type=DRIVER_GENERIC,
	.probe=dwc3_host_probe,
	.remove=dwc3_host_remove,
	.data_size=sizeof(dwc3_host),
	.of=dwc3_host_of_match,
	.of_check=dwc3_host_of_check,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(dwc3_host_driver);
#endif
