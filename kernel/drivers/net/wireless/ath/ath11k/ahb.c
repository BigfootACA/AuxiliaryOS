/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/device-handoff.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include"qmi.h"

struct ath11k_ahb{
	device*dev;
	struct ath11k_qmi qmi;
	delayed_work work;
	bool initialized,stopping;
};

static int memory_resource(device*dev,unsigned index,uint64_t*base,uint64_t*size){
	of_node memory;
	uint32_t phandle;
	int r=of_read_u32_index(&dev->of,"memory-region",index,&phandle);
	if(r)return r;
	if((r=of_find_node_by_phandle(&dev->of,phandle,&memory)))return r;
	if((r=of_reserved_memory_claim(&memory)))return r;
	if((r=of_address_to_resource(&memory,0,base,size)))return r;
	return !*size||*base>UINT64_MAX-*size?EINVAL:0;
}

static void ath11k_ahb_work(work_struct*work){
	struct ath11k_ahb*ar=container_of(to_delayed_work(work),struct ath11k_ahb,work);
	int r;
	if(__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))return;
	if(device_handoff_mutation_begin())goto again;
	if(!firmware_root_available()){device_handoff_mutation_end();goto again;}
	if(!ar->initialized){
		r=ath11k_qmi_init(&ar->qmi,ar->dev,ath11k_hw_of_lookup("qcom,wcn6750-wifi"),QRTR_NODE_BCAST);
		if(r)goto fail;
		ar->initialized=true;
	}
	r=ath11k_qmi_poll(&ar->qmi,timer_read_milliseconds());
	if(r&&r!=EAGAIN)goto fail;
	device_handoff_mutation_end();
again:
	if(!__atomic_load_n(&ar->stopping,__ATOMIC_ACQUIRE))schedule_delayed_work(&ar->work,20);
	return;
fail:
	dev_error(ar->dev,"ath11k AHB startup failed: %s (WLFW state %u)",strerror(r),ar->qmi.state);
	device_handoff_mutation_end();
}

static int ath11k_ahb_probe(device*dev){
	struct ath11k_ahb*ar;
	of_node rproc;
	uint32_t phandle;
	uint64_t fw_base,fw_size,ce_base,ce_size;
	int r;
	if((r=of_read_u32(&dev->of,"qcom,rproc",&phandle)))return r;
	if((r=of_find_node_by_phandle(&dev->of,phandle,&rproc)))return r;
	if(!of_is_enabled(&rproc))return ENODEV;
	if((r=memory_resource(dev,0,&fw_base,&fw_size)))return r;
	if((r=memory_resource(dev,1,&ce_base,&ce_size)))return r;
	if(fw_base<ce_base+ce_size&&ce_base<fw_base+fw_size)return EINVAL;
	if(!(ar=zalloc(sizeof(*ar))))return ENOMEM;
	ar->dev=dev;
	INIT_DELAYED_WORK(&ar->work,ath11k_ahb_work);
	dev->data=ar;
	schedule_delayed_work(&ar->work,20);
	dev_debug(dev,"ath11k AHB waiting for WPSS WLFW service instance 3");
	return 0;
}

static int ath11k_ahb_remove(device*dev){
	struct ath11k_ahb*ar=dev?dev->data:NULL;
	int r;
	if(!ar)return 0;
	__atomic_store_n(&ar->stopping,true,__ATOMIC_RELEASE);
	cancel_delayed_work_sync(&ar->work);
	if((r=ath11k_qmi_deinit(&ar->qmi,false)))return r;
	free(ar),dev->data=NULL;
	return 0;
}

static const of_match ath11k_ahb_matches[]={
	{"qcom,wcn6750-wifi",NULL},{NULL,NULL},
};

static driver ath11k_ahb_driver={
	.id="ath11k-ahb",.name="ath11k AHB",.type=DRIVER_NET,
	.of=(void*)ath11k_ahb_matches,.probe=ath11k_ahb_probe,.remove=ath11k_ahb_remove,
	.features={.irq=1},
};
REGISTER_DRIVER(ath11k_ahb_driver);
