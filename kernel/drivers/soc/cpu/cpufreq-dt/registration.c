/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic CPUFreq DT driver registration and lifecycle. */

#define TAG "cpufreq-dt"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"cpufreq-dt.h"

static int cpufreq_dt_probe(device*dev){
	cpufreq_dt*owner=dev?dev->data:NULL;
	int r,cleanup;
	if(unlikely(!owner))return EINVAL;
	if((r=cpufreq_dt_unregister_domains(owner))!=0)return r;
	cpufreq_dt_release(owner);
	memzero(owner,sizeof(*owner));
	owner->dev=dev;
	if((r=cpufreq_dt_collect_cpus(owner))!=0)goto fail;
	for(size_t i=0;i<owner->domain_count;i++)if((r=cpufreq_dt_domain_init(&owner->domains[i],i))!=0)goto fail;
	dev_info(dev,"CPUFreq DT ready: %zu domain%s",owner->domain_count,owner->domain_count==1?"":"s");
	return 0;
fail:
	cleanup=cpufreq_dt_unregister_domains(owner);
	if(cleanup)dev_warn(dev,"CPUFreq cleanup failed: %s",strerror(cleanup));
	cpufreq_dt_release(owner);
	return cleanup?:r;
}

static int cpufreq_dt_remove(device*dev){
	cpufreq_dt*owner=dev?dev->data:NULL;
	int r;
	if(unlikely(!owner))return EINVAL;
	if((r=cpufreq_dt_unregister_domains(owner))!=0)return r;
	cpufreq_dt_release(owner);
	return 0;
}

static driver cpufreq_dt_driver={
	.id="cpufreq-dt",
	.name="Generic CPUFreq DT",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(cpufreq_dt),
	.probe=cpufreq_dt_probe,
	.remove=cpufreq_dt_remove,
};

REGISTER_DRIVER(cpufreq_dt_driver);

static bool cpufreq_dt_is_supported_soc(void){
	const char*compatible;
	int count,length;
	if(!fdt_address)return false;
	count=fdt_stringlist_count(fdt_address,0,"compatible");
	for(int i=0;i<count;i++){
		compatible=fdt_stringlist_get(fdt_address,0,"compatible",i,&length);
		if(!compatible)continue;
		if((length>9&&!strncmp(compatible,"rockchip,",9))||(length>10&&!strncmp(compatible,"allwinner,",10)))return true;
	}
	return false;
}

static bool cpufreq_dt_has_cpu_opp(void){
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		of_node table;
		bool shared;
		if(cpus_virt_map[i]&&cpufreq_dt_cpu_table(cpus_virt_map[i],&table,&shared)==0)return true;
	}
	return false;
}

static void cpufreq_dt_init(void){
	device*dev;
	int r;
	if(!cpufreq_dt_is_supported_soc()||!cpufreq_dt_has_cpu_opp())return;
	if(!(dev=device_create_by_driver(&cpufreq_dt_driver))){
		log_warn("create cpufreq-dt device failed: %s",strerr);
		return;
	}
	strlcpy(dev->id,"cpufreq-dt",sizeof(dev->id));
	if((r=device_register(drv_system,dev))!=0){
		log_warn("register cpufreq-dt device failed: %s",strerror(r));
		free(dev->data);
		free(dev);
	}
}

KERNEL_CONSTRUCTOR(cpufreq_dt_init);
