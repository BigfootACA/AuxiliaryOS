/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "hym8563"
#include"hym8563-internal.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>

static int hym_register_clock(hym8563*hym){
	uint32_t cells;
	char*name;
	int r;
	if(of_read_u32(&hym->client->of_node,"#clock-cells",&cells)<0)return 0;
	if(cells!=0)return EINVAL;
	strlcpy(hym->clock_name,"hym8563-clkout",sizeof(hym->clock_name));
	name=of_read_string_index(&hym->client->of_node,"clock-output-names",0,NULL);
	if(name){
		strlcpy(hym->clock_name,name,sizeof(hym->clock_name));
		free(name);
	}
	CHKRET(i2c_smbus_write_byte_data(hym->client,HYM8563_CLKOUT,0));
	hym->clkout=(clk_hw){
		.name=hym->clock_name,
		.ops=&hym_clk_ops,
		.private=hym,
	};
	if((r=clk_hw_register(&hym->clkout))!=0)return r;
	hym->clock_registered=true;
	hym->clocks[0]=&hym->clkout;
	hym->provider=(clk_provider){
		.dev=&hym->rtc_dev,
		.of_fdt=of_node_get_fdt(&hym->client->of_node),
		.of_node=hym->client->of_node.node,
		.of_node_valid=true,
		.clocks=hym->clocks,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&hym->provider))!=0){
		(void)clk_hw_unregister(&hym->clkout);
		hym->clock_registered=false;
		return r;
	}
	hym->provider_registered=true;
	return 0;
}

static int hym_init_device(hym8563*hym){
	uint8_t control;
	int r;
	if(
		(r=i2c_smbus_write_byte_data(hym->client,HYM8563_CTL1,0))!=0||
		(r=i2c_smbus_read_byte_data(hym->client,HYM8563_CTL2,&control))!=0
	)
		return r;
	control&=(uint8_t)~(HYM8563_CTL2_AIE|HYM8563_CTL2_TIE|
		HYM8563_CTL2_AF|HYM8563_CTL2_TF|HYM8563_CTL2_TI_TP);
	return i2c_smbus_write_byte_data(hym->client,HYM8563_CTL2,control);
}

static int hym_probe(i2c_client*client,const i2c_device_id*id){
	hym8563*hym;
	irq_type type;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(hym=zalloc(sizeof(*hym)))))return ENOMEM;
	hym->client=client;
	mutex_init(&hym->op_lock,"hym8563-ops");
	spinlock_init(&hym->irq_lock);
	hym->irq_wait=(wait_queue)wait_queue_initiator("hym8563-irq");
	strlcpy(hym->rtc_dev.id,"hym8563-rtc",sizeof(hym->rtc_dev.id));
	hym->rtc_dev.data=hym;
	if((r=hym_init_device(hym))!=0)goto fail;
	if((r=hym_register_clock(hym))!=0)goto fail;
	if(of_irq_get(&client->of_node,0,&hym->irq,&type)==0){
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(hym->irq,type))!=0&&r!=ENOTSUP)
			goto fail;
		if((r=hym_start_irq(hym))!=0)goto fail;
	}
	client->data=hym;
	r=rtc_register_ops(&hym->rtc_dev,&hym_rtc_ops);
	if(r&&r!=EEXIST){
		dev_warn(client->adapter->dev,"HYM8563 calendar is not usable: %s",strerror(r));
	}else log_info("HYM8563 RTC and clock output registered");
	return 0;
fail:
	hym_stop_irq(hym);
	if(hym->provider_registered)(void)clk_provider_unregister(&hym->provider);
	if(hym->clock_registered)(void)clk_hw_unregister(&hym->clkout);
	free(hym);
	return r;
}

static const i2c_device_id hym_ids[]={
	{"hym8563",0},{{0},0},
};

static const of_match hym_matches[]={
	{"haoyu,hym8563",NULL},{NULL,NULL},
};

static i2c_driver hym_driver={
	.name="rtc-hym8563",
	.id_table=hym_ids,
	.of_match_table=hym_matches,
	.probe=hym_probe,
};

static void hym_driver_init(void){
	int r=i2c_register_driver(&hym_driver);
	if(r&&r!=EEXIST)log_warn("HYM8563 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(hym_driver_init);
