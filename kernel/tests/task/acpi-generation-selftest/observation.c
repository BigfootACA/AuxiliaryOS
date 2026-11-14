/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"
#include<kernel/core/device-snapshot.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu.h>
#include<stdio.h>

typedef struct observation_state{
	unsigned descriptions;
	unsigned removals;
	unsigned uid;
	bool looked_up;
	bool removal_blocked;
	bool guest;
}observation_state;

static int fixture_probe(device*dev){
	return dev->data?0:EINVAL;
}

static int fixture_remove(device*dev){
	observation_state*state=dev->data;
	state->removals++;
	return 0;
}

static bool allow_fixture(const device*dev,void*context){
	return dev==context;
}

static int fixture_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	observation_state*state=dev->data;
	state->descriptions++;
	state->looked_up=device_find_by_id(dev->id)==dev;
	state->removal_blocked=driver_call_remove(dev)==EBUSY;
	state->guest=context->view==ACPI_RESOURCE_VIEW_GUEST;
	/* A real scheduler wait proves the description does not hold devs_lock. */
	task_msleep(1);
	acpi_object_description object={
		.kind=ACPI_OBJECT_UART,
		.uid=state->uid,
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x10100000+state->uid*0x1000,.size=0x1000,.gsi=33},
	};
	snprintf(object.name,sizeof(object.name),"TST%u",state->uid);
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops fixture_acpi={.describe=fixture_describe};
static const driver fixture_driver={
	.id="acpi-observation-fixture",
	.name="ACPI observation test fixture",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(observation_state),
	.probe=fixture_probe,
	.remove=fixture_remove,
	.acpi=&fixture_acpi,
};

typedef struct removal_probe{
	device*dev;
	int result;
}removal_probe;

static int removal_worker(void*context){
	removal_probe*probe=context;
	probe->result=device_unregister(probe->dev);
	return 0;
}

void acpi_observation_tests(void){
	device*dev=device_create_by_driver(&fixture_driver);
	acpi_generation_check(dev!=NULL,"create a device with a separate ACPI description callback");
	if(!dev)return;
	strlcpy(dev->id,"acpi-observation-fixture",sizeof(dev->id));
	((observation_state*)dev->data)->uid=0;
	bool registered=device_register(drv_system,dev)==0;
	acpi_generation_check(registered,"publish the description fixture through the real device registry");
	if(!registered)goto free_device;
	acpi_generation_check(!driver_call_probe(dev),"start the actual fixture driver");
	device_snapshot*first=device_snapshot_take(),*second=device_snapshot_take();
	acpi_generation_check(first&&second,"multiple independent observations may pin a registry generation");
	if(first&&second){
		bool found=false;
		for(size_t i=0;i<device_snapshot_count(first);i++)if(device_snapshot_at(first,i)==dev)found=true;
		acpi_generation_check(found&&!device_snapshot_at(first,device_snapshot_count(first)),"iterate pinned devices with bounded indices");
		acpi_generation_check(driver_call_remove(dev)==EBUSY&&dev->status==DEVICE_STARTED,"pin excludes remove without changing its state");
		device_handoff_plan*plan=device_handoff_prepare();
		acpi_generation_check(!plan&&errno==EBUSY,"handoff capture cannot race a live device description");
		if(plan)device_handoff_destroy(plan);
		removal_probe probe={.dev=dev,.result=EINPROGRESS};
		task*worker=task_create_kernel_ex("acpi-remove-probe",removal_worker,&probe,TASK_PRIORITY_DEFAULT,false);
		if(worker){
			unsigned target=0;
			for(unsigned i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
				target=i;
				break;
			}
			int error=task_bind_cpu(worker,target);
			if(!error)error=task_start(worker);
			if(!error){
				acpi_generation_check(!task_join(worker,NULL)&&probe.result==EBUSY,"an independent CPU cannot unregister a pinned device");
			}else{
				acpi_generation_check(false,"start the independent removal thread");
				task_free(worker);
			}
		}else acpi_generation_check(false,"allocate an independent removal thread");
	}
	device_snapshot_release(first);
	if(second)acpi_generation_check(driver_call_remove(dev)==EBUSY,"the last observation controls device lifetime until its release");
	device_snapshot_release(second);
	acpi_description_context context={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=2,
		.major=6,
		.minor=6,
		.device_allowed=allow_fixture,
		.policy=dev,
	};
	acpi_description_builder*builder=acpi_description_create(&context);
	if(builder){
		acpi_generation_check(!acpi_description_collect_drivers(builder),"invoke a policy-filtered driver callback in a sleepable pinned snapshot");
		observation_state*state=dev->data;
		acpi_generation_check(
			state->descriptions==1&&state->looked_up&&state->removal_blocked&&state->guest,
			"callback preserves locks, lifecycle and guest resource view"
		);
		acpi_generation_check(acpi_description_count(builder)==1&&!acpi_description_seal(builder),"collect typed objects without a table database alias");
		acpi_description_destroy(builder);
	}else acpi_generation_check(false,"create a policy-filtered description transaction");
	/* A second device shows the customer view against the physical view. */
	device*other=device_create_by_driver(&fixture_driver);
	acpi_generation_check(other!=NULL,"create a second device with its own description");
	if(other){
		strlcpy(other->id,"acpi-observation-fixture-b",sizeof(other->id));
		((observation_state*)other->data)->uid=1;
		bool registered=device_register(drv_system,other)==0;
		acpi_generation_check(registered,"publish the second description fixture");
		if(registered&&!driver_call_probe(other)){
			acpi_description_context physical={
				.view=ACPI_RESOURCE_VIEW_PHYSICAL,
				.generation=3,
				.major=6,
				.minor=6,
			};
			acpi_description_builder*host=acpi_description_create(&physical);
			if(host){
				acpi_generation_check(!acpi_description_collect_drivers(host),"collect every device for the physical view");
				acpi_generation_check(acpi_description_count(host)==2,"the physical view holds both described devices");
				acpi_description_destroy(host);
			}else acpi_generation_check(false,"create the physical view transaction");
			acpi_description_context customer={
				.view=ACPI_RESOURCE_VIEW_GUEST,
				.generation=3,
				.major=6,
				.minor=6,
				.device_allowed=allow_fixture,
				.policy=dev,
			};
			acpi_description_builder*guest=acpi_description_create(&customer);
			if(guest){
				acpi_generation_check(!acpi_description_collect_drivers(guest),"collect the customer view with its own policy");
				acpi_generation_check(acpi_description_count(guest)==1,"the customer view holds only the devices it owns");
				acpi_object_token token=0;
				acpi_generation_check(
					!acpi_description_find(guest,ACPI_OBJECT_UART,0,&token)&&
					acpi_description_find(guest,ACPI_OBJECT_UART,1,&token)==ENOENT,
					"the customer view does not reference a host only device"
				);
				acpi_description_destroy(guest);
			}else acpi_generation_check(false,"create the customer view transaction");
			acpi_generation_check(!device_unregister(other),"release the second description fixture");
		}
	}
	acpi_generation_check(!device_unregister(dev),"after all pins release the real unregister path runs");
	acpi_generation_check(((observation_state*)dev->data)->removals==1,"run the removal callback once after its description completes");
	if(dev->parent)return;
free_device:
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}
