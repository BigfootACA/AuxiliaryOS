/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "fusb302-registration"
#include"fusb302.h"
#include<kernel/core/of.h>

static int fusb_stop_worker(fusb302_data*fusb){
	int r;
	if(!fusb||!fusb->worker_started||!fusb->irq_worker)return 0;
	__atomic_store_n(&fusb->stopping,true,__ATOMIC_RELEASE);
	complete_all(&fusb->irq_event);
	do{
		r=task_join(fusb->irq_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	fusb->irq_worker=NULL;
	fusb->worker_started=false;
	return 0;
}

static int fusb_register_irq(fusb302_data*fusb){
	int direct,r;
	direct=of_irq_get(&fusb->client->of_node,0,&fusb->irq,&fusb->irq_type);
	if(direct){
		if(!fusb_prop_present(&fusb->client->of_node,"fcs,int_n-gpios"))return direct;
		errno=0;
		fusb->int_gpio=gpiod_get(&fusb->dev,"fcs,int_n",0);
		if(!fusb->int_gpio)return errno?:EPROBE_DEFER;
		if((r=gpiod_request(fusb->int_gpio,"fusb302-int"))!=0)return r;
		if((r=gpiod_direction_input(fusb->int_gpio))!=0)return r;
		if((r=gpiod_to_irq(fusb->int_gpio,&fusb->irq))!=0)return r;
		fusb->irq_type=IRQ_TYPE_LEVEL_LOW;
	}
	if((r=irq_register(fusb->irq,fusb_irq,fusb,"fusb302"))!=0)return r;
	fusb->irq_registered=true;
	if(fusb->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(fusb->irq,fusb->irq_type))!=0)return r;
	return 0;
}

static int fusb_unregister_irq(fusb302_data*fusb){
	int r;
	if(!fusb)return 0;
	if(fusb->irq_registered){
		irq_disable(fusb->irq);
		if((r=irq_unregister_handler(fusb->irq,fusb_irq,fusb))!=0&&r!=ENOENT){
			irq_enable(fusb->irq);
			return r;
		}
		fusb->irq_registered=false;
	}
	if(fusb->int_gpio){
		gpiod_put(fusb->int_gpio);
		fusb->int_gpio=NULL;
	}
	return 0;
}

static int fusb_shutdown_hardware(fusb302_data*fusb){
	int first=0,r;
	if(!fusb||!fusb->hw_touched)return 0;
	r=fusb_tcpc_set_pd_rx(&fusb->tcpc,false);
	if(r&&!first)first=r;
	r=fusb_tcpc_set_vconn(&fusb->tcpc,false);
	if(r&&!first)first=r;
	r=fusb_tcpc_set_cc(&fusb->tcpc,TYPEC_CC_OPEN);
	if(r&&!first)first=r;
	return first;
}

static int fusb_release(fusb302_data*fusb){
	int first=0,r;
	if(!fusb)return 0;
	if((r=fusb_unregister_irq(fusb))!=0)return r;
	if((r=fusb_stop_worker(fusb))!=0)return r;
	if(fusb->port){
		if((r=tcpm_unregister_port(fusb->port))!=0)return r;
		fusb->port=NULL;
	}
	r=fusb_shutdown_hardware(fusb);
	if(r&&!first)first=r;
	if(fusb->vbus&&fusb->vbus_on){
		r=regulator_disable(fusb->vbus);
		if(!r)fusb->vbus_on=false;
		else if(!first)first=r;
	}
	if(first)return first;
	if(fusb->vbus){
		regulator_put(fusb->vbus);
		fusb->vbus=NULL;
	}
	return 0;
}

static int fusb302_probe(i2c_client*client,const i2c_device_id*id){
	fusb302_data*fusb;
	fdt tree;
	int connector,r;
	(void)id;
	if(!client||client->data||!client->adapter||!client->adapter->dev)return EINVAL;
	if(!(tree=of_node_get_fdt(&client->of_node)))return ENODEV;
	if(!(fusb=zalloc(sizeof(*fusb))))return ENOMEM;
	fusb->client=client;
	fusb->cc1=fusb->cc2=TYPEC_CC_OPEN;
	fusb->pull=TYPEC_CC_OPEN;
	fusb->polarity=TYPEC_POLARITY_CC1;
	fusb->irq_event=(completion)completion_initiator("fusb302-irq");
	mutex_init(&fusb->lock,"fusb302");
	fusb->dev=(device){
		.id="fusb302",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	client->data=fusb;
	connector=of_subnode_offset(tree,client->of_node.node,"connector");
	if(connector>=0)fusb->connector=(of_node){
		.fdt=client->of_node.fdt,
		.node=connector,
	};
	else fusb->connector=client->of_node;
	fusb->force_vbus_toggle=fusb_prop_present(&client->of_node,"fcs,force-vbus-toggle");
	errno=0;
	fusb->vbus=regulator_get(&fusb->dev,"vbus");
	if(!fusb->vbus){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	fusb->tcpc=(tcpc_dev){
		.connector=&fusb->connector,
		.driver_data=fusb,
		.init=fusb_tcpc_init,
		.get_vbus=fusb_tcpc_get_vbus,
		.set_cc=fusb_tcpc_set_cc,
		.get_cc=fusb_tcpc_get_cc,
		.set_polarity=fusb_tcpc_set_polarity,
		.set_vconn=fusb_tcpc_set_vconn,
		.set_vbus=fusb_tcpc_set_vbus,
		.set_pd_rx=fusb_tcpc_set_pd_rx,
		.set_roles=fusb_tcpc_set_roles,
		.start_toggling=fusb_tcpc_start_toggling,
		.try_role=fusb_tcpc_try_role,
		.pd_transmit=fusb_tcpc_pd_transmit,
	};
	fusb->irq_worker=task_create_kernel_ex(
		"fusb302-irq",fusb_irq_worker,fusb,TASK_PRIORITY_DEFAULT,false
	);
	if(!fusb->irq_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(fusb->irq_worker))!=0){
		task_free(fusb->irq_worker);
		fusb->irq_worker=NULL;
		goto fail;
	}
	fusb->worker_started=true;
	if((r=fusb_register_irq(fusb))!=0)goto fail;
	fusb->port=tcpm_register_port(&fusb->dev,&fusb->tcpc);
	if(!fusb->port){
		r=errno?:EIO;
		goto fail;
	}
	irq_enable(fusb->irq);
	return 0;
fail:
	{
		int cleanup=fusb_release(fusb);
		if(cleanup){
			dev_warn(
				&fusb->dev,"keeping failed probe state because rollback failed: %s",strerror(cleanup)
			);
			return 0;
		}
	}
	client->data=NULL;
	free(fusb);
	return r;
}

static int fusb302_remove(i2c_client*client){
	fusb302_data*fusb=client?client->data:NULL;
	int r;
	if(!fusb)return 0;
	if((r=fusb_release(fusb))!=0)return r;
	client->data=NULL;
	free(fusb);
	return 0;
}

static const of_match fusb302_of_match[]={
	{"fcs,fusb302",NULL},
	{NULL,NULL},
};

static const i2c_device_id fusb302_ids[]={
	{"typec_fusb302",0},
	{"fusb302",0},
	{{0},0},
};

static i2c_driver fusb302_driver={
	.name="typec_fusb302",
	.id_table=fusb302_ids,
	.of_match_table=fusb302_of_match,
	.probe=fusb302_probe,
	.remove=fusb302_remove,
};

static void fusb302_init(void){
	int r=i2c_register_driver(&fusb302_driver);
	if(r&&r!=EEXIST)log_warn("FUSB302 registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(fusb302_init);
