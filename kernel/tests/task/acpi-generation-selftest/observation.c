/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"
#include"../../../firmware/acpi/description-private.h"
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
	char name[5];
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

static bool allow_fixture_pair(const device*dev,void*context){
	const device*const*owned=context;
	return dev==owned[0]||dev==owned[1];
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
	snprintf(object.name,sizeof(object.name),"%s",state->name);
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

/* A device whose driver cannot describe it in the ACPI table set. */
static int unsupported_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	observation_state*state=dev->data;
	(void)context;(void)builder;
	state->descriptions++;
	return ENOTSUP;
}

static const driver_acpi_ops unsupported_acpi={.describe=unsupported_describe};

static const driver unsupported_driver={
	.id="acpi-observation-unsupported",
	.name="ACPI observation test device without a description",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(observation_state),
	.probe=fixture_probe,
	.remove=fixture_remove,
	.acpi=&unsupported_acpi,
};

/* A device whose driver adds an object before it reports that the device
 * cannot be described. */
static int partial_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	observation_state*state=dev->data;
	(void)context;
	state->descriptions++;
	acpi_object_description object={
		.kind=ACPI_OBJECT_UART,
		.uid=state->uid,
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x10100000+state->uid*0x1000,.size=0x1000,.gsi=33},
	};
	snprintf(object.name,sizeof(object.name),"%s",state->name);
	acpi_object_token token;
	int error=acpi_description_add(builder,&object,&token);
	if(error)return error;
	return ENOTSUP;
}

static const driver_acpi_ops partial_acpi={.describe=partial_describe};

static const driver partial_driver={
	.id="acpi-observation-partial",
	.name="ACPI observation test device with a partial description",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(observation_state),
	.probe=fixture_probe,
	.remove=fixture_remove,
	.acpi=&partial_acpi,
};

/* A device whose driver fails to describe it. */
static int broken_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	observation_state*state=dev->data;
	(void)context;(void)builder;
	state->descriptions++;
	return EINVAL;
}

static const driver_acpi_ops broken_acpi={.describe=broken_describe};

static const driver broken_driver={
	.id="acpi-observation-broken",
	.name="ACPI observation test device with a failing description",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(observation_state),
	.probe=fixture_probe,
	.remove=fixture_remove,
	.acpi=&broken_acpi,
};

/* A device whose driver replaces an object so often that the description
 * cannot be undone any more. */
static int undoable_describe(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	observation_state*state=dev->data;
	(void)context;
	state->descriptions++;
	acpi_object_description object={
		.kind=ACPI_OBJECT_UART,
		.uid=state->uid,
		.uart={.type=ACPI_SERIAL_PL011,.width=ACPI_SERIAL_32BIT,.base=0x10100000+state->uid*0x1000,.size=0x1000,.gsi=33},
	};
	snprintf(object.name,sizeof(object.name),"%s",state->name);
	acpi_object_token token;
	int error=acpi_description_add(builder,&object,&token);
	if(error)return error;
	for(unsigned i=0;i<=ACPI_OBJECT_LIMIT;i++){
		error=acpi_description_put(builder,token,&object);
		if(error)break;
	}
	/* The driver fails after the description cannot be undone. */
	return EINVAL;
}

static const driver_acpi_ops undoable_acpi={.describe=undoable_describe};

static const driver undoable_driver={
	.id="acpi-observation-undoable",
	.name="ACPI observation test device with an undoable description",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(observation_state),
	.probe=fixture_probe,
	.remove=fixture_remove,
	.acpi=&undoable_acpi,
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
	((observation_state*)dev->data)->uid=0x200;
	strlcpy(((observation_state*)dev->data)->name,"TST0",sizeof(((observation_state*)dev->data)->name));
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
		((observation_state*)other->data)->uid=0x201;
		strlcpy(((observation_state*)other->data)->name,"TST1",sizeof(((observation_state*)other->data)->name));
		bool registered=device_register(drv_system,other)==0;
		acpi_generation_check(registered,"publish the second description fixture");
		if(registered&&!driver_call_probe(other)){
			/* The physical view names the devices it owns; a device that
			 * cannot describe itself is left out of the table set. */
			const device*owned[2]={dev,other};
			acpi_description_context physical={
				.view=ACPI_RESOURCE_VIEW_PHYSICAL,
				.generation=3,
				.major=6,
				.minor=6,
				.device_allowed=allow_fixture_pair,
				.policy=(void*)owned,
			};
			acpi_description_builder*host=acpi_description_create(&physical);
			if(host){
				acpi_generation_check(!acpi_description_collect_drivers(host),"collect the owned devices for the physical view");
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
					!acpi_description_find(guest,ACPI_OBJECT_UART,0x200,&token)&&
					acpi_description_find(guest,ACPI_OBJECT_UART,0x201,&token)==ENOENT,
					"the customer view does not reference a host only device"
				);
				acpi_description_destroy(guest);
			}else acpi_generation_check(false,"create the customer view transaction");
			/* The platform view has no device policy: a device that
			 * cannot be described is left out, a device that fails to
			 * describe aborts the collection. */
			device*unsupported=device_create_by_driver(&unsupported_driver);
			acpi_generation_check(unsupported!=NULL,"create a device without a description");
			if(unsupported){
				strlcpy(unsupported->id,"acpi-observation-unsupported",sizeof(unsupported->id));
				((observation_state*)unsupported->data)->uid=0x202;
				bool published=device_register(drv_system,unsupported)==0;
				acpi_generation_check(published,"publish the device without a description");
				if(published&&!driver_call_probe(unsupported)){
					acpi_description_context open={
						.view=ACPI_RESOURCE_VIEW_PHYSICAL,
						.generation=4,
						.major=6,
						.minor=6,
					};
					acpi_description_builder*platform=acpi_description_create(&open);
					if(platform){
						int failure=acpi_description_collect_drivers(platform);
						acpi_generation_check(!failure,"the unrestricted physical view collects the platform devices");
						if(failure)log_info("acpi: the unrestricted physical view failed with %d",failure);
						acpi_generation_check(
							acpi_description_count(platform)>=2,
							"the unrestricted physical view holds the described devices"
						);
						acpi_generation_check(
							((observation_state*)unsupported->data)->descriptions==1,
							"a device that cannot be described does not stop the physical view"
						);
						acpi_description_destroy(platform);
					}else acpi_generation_check(false,"create the unrestricted physical view transaction");
					/* The customer view does not skip a device that cannot
					 * describe itself. */
					acpi_description_context customer={
						.view=ACPI_RESOURCE_VIEW_GUEST,
						.generation=4,
						.major=6,
						.minor=6,
						.device_allowed=allow_fixture,
						.policy=unsupported,
					};
					acpi_description_builder*guest=acpi_description_create(&customer);
					if(guest){
						acpi_generation_check(
							acpi_description_collect_drivers(guest)==ENOTSUP,
							"the customer view does not skip a device that cannot describe itself"
						);
						acpi_description_destroy(guest);
					}else acpi_generation_check(false,"create the customer view of a device without a description");
				}
			}
			/* A device that describes itself only halfway leaves no
			 * object behind when it cannot be described. */
			acpi_description_context baseline={
				.view=ACPI_RESOURCE_VIEW_PHYSICAL,
				.generation=6,
				.major=6,
				.minor=6,
			};
			acpi_description_builder*before=acpi_description_create(&baseline);
			size_t described=0;
			if(before){
				int failure=acpi_description_collect_drivers(before);
				acpi_generation_check(!failure,"collect the platform devices before the partial device");
				if(failure)log_info("acpi: the physical view before the partial device failed with %d",failure);
				described=acpi_description_count(before);
				acpi_description_destroy(before);
			}else acpi_generation_check(false,"create the physical view before the partial device");
			device*partial=device_create_by_driver(&partial_driver);
			acpi_generation_check(partial!=NULL,"create a device with a partial description");
			if(partial){
				strlcpy(partial->id,"acpi-observation-partial",sizeof(partial->id));
				((observation_state*)partial->data)->uid=0x204;
				strlcpy(((observation_state*)partial->data)->name,"TST2",sizeof(((observation_state*)partial->data)->name));
				bool published=device_register(drv_system,partial)==0;
				acpi_generation_check(published,"publish the device with a partial description");
				if(published&&!driver_call_probe(partial)){
					acpi_description_context open={
						.view=ACPI_RESOURCE_VIEW_PHYSICAL,
						.generation=7,
						.major=6,
						.minor=6,
					};
					acpi_description_builder*platform=acpi_description_create(&open);
					if(platform){
						int failure=acpi_description_collect_drivers(platform);
						acpi_generation_check(!failure,"the physical view collects the platform devices with a partial description");
						if(failure)log_info("acpi: the physical view with a partial description failed with %d",failure);
						acpi_object_token token=0;
						acpi_generation_check(
							acpi_description_find(platform,ACPI_OBJECT_UART,0x204,&token)==ENOENT,
							"a device that describes itself halfway leaves no object behind"
						);
						acpi_generation_check(
							acpi_description_count(platform)==described,
							"the skipped device does not change the described objects"
						);
						acpi_description_destroy(platform);
					}else acpi_generation_check(false,"create the physical view with a partial description");
				}
				acpi_generation_check(!device_unregister(partial),"release the device with a partial description");
			}
			/* A description that cannot be undone stops the collection. */
			device*undoable=device_create_by_driver(&undoable_driver);
			acpi_generation_check(undoable!=NULL,"create a device with an undoable description");
			if(undoable){
				strlcpy(undoable->id,"acpi-observation-undoable",sizeof(undoable->id));
				((observation_state*)undoable->data)->uid=0x205;
				strlcpy(((observation_state*)undoable->data)->name,"TST3",sizeof(((observation_state*)undoable->data)->name));
				bool published=device_register(drv_system,undoable)==0;
				acpi_generation_check(published,"publish the device with an undoable description");
				if(published&&!driver_call_probe(undoable)){
					acpi_description_context open={
						.view=ACPI_RESOURCE_VIEW_PHYSICAL,
						.generation=7,
						.major=6,
						.minor=6,
					};
					acpi_description_builder*platform=acpi_description_create(&open);
					if(platform){
						acpi_generation_check(
							acpi_description_collect_drivers(platform)==ENOSPC,
							"a description that cannot be undone stops the collection"
						);
						acpi_description_destroy(platform);
					}else acpi_generation_check(false,"create the undoable physical view transaction");
				}
				acpi_generation_check(!device_unregister(undoable),"release the device with an undoable description");
			}
			device*broken=device_create_by_driver(&broken_driver);
			acpi_generation_check(broken!=NULL,"create a device with a failing description");
			if(broken){
				strlcpy(broken->id,"acpi-observation-broken",sizeof(broken->id));
				((observation_state*)broken->data)->uid=0x203;
				bool published=device_register(drv_system,broken)==0;
				acpi_generation_check(published,"publish the device with a failing description");
				if(published&&!driver_call_probe(broken)){
					acpi_description_context open={
						.view=ACPI_RESOURCE_VIEW_PHYSICAL,
						.generation=5,
						.major=6,
						.minor=6,
					};
					acpi_description_builder*platform=acpi_description_create(&open);
					if(platform){
						acpi_generation_check(
							acpi_description_collect_drivers(platform)==EINVAL,
							"a device that fails to describe aborts the physical view"
						);
						acpi_description_destroy(platform);
					}else acpi_generation_check(false,"create the failing physical view transaction");
				}
			}
			if(unsupported)acpi_generation_check(!device_unregister(unsupported),"release the device without a description");
			if(broken)acpi_generation_check(!device_unregister(broken),"release the device with a failing description");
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
