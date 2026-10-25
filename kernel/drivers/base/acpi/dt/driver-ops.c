/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<stdlib.h>
#ifdef ACPI_DT_HOST
static const acpi_dt_owner legacy_host __attribute__((used,section("acpi_drivers"),aligned(sizeof(void*))))={0};
#else
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/spi.h>
#endif

static size_t count_ops(const driver_acpi_ops*ops){
	size_t count=0;
	for(;ops;ops=ops->dt_next)count++;
	return count;
}

static void append_ops(const driver_acpi_ops**out,size_t*count,const driver_acpi_ops*ops){
	for(;ops;ops=ops->dt_next){
		size_t i;
		for(i=0;i<*count;i++)if(out[i]==ops)break;
		if(i==*count)out[(*count)++]=ops;
	}
}

int acpi_dt_collect_owners(acpi_dt_owner**result,size_t*count){
	#ifdef ACPI_DT_HOST
	extern const acpi_dt_owner __start_acpi_drivers[],__stop_acpi_drivers[];
	size_t capacity=(size_t)(__stop_acpi_drivers-__start_acpi_drivers);
	#else
	size_t capacity=initdata_get_count();
	#endif
	acpi_dt_owner*owners=calloc(capacity?:1,sizeof(*owners));
	if(!owners)return ENOMEM;
	*count=0;
	#ifdef ACPI_DT_HOST
	memcpy(owners,__start_acpi_drivers,capacity*sizeof(*owners));
	*count=capacity;
	#else
	for(size_t i=0;i<capacity;i++){
		const initdata_item*item=initdata_get_item(i);
		acpi_dt_owner owner={0};
		if(!item->value)continue;
		switch(item->type){
			case INITDATA_DRIVER:{
				const driver*drv=item->value;
				owner=(acpi_dt_owner){drv->of,drv->acpi,drv->features.describe_only};
				break;
			}
			case INITDATA_I2C_DRIVER:{
				const i2c_driver*drv=item->value;
				owner=(acpi_dt_owner){drv->of_match_table,drv->acpi,false};
				break;
			}
			case INITDATA_SPI_DRIVER:{
				const spi_driver*drv=item->value;
				owner=(acpi_dt_owner){drv->of_match_table,drv->acpi,false};
				break;
			}
			default:continue;
		}
		owners[(*count)++]=owner;
	}
	#endif
	*result=owners;
	return 0;
}

int acpi_dt_collect_ops(const driver_acpi_ops***result,size_t*count){
	acpi_dt_owner*owners;
	size_t owner_count,capacity=acpi_dt_legacy_count;
	int error=acpi_dt_collect_owners(&owners,&owner_count);
	if(error)return error;
	for(size_t i=0;i<owner_count;i++)capacity+=count_ops(owners[i].ops);
	const driver_acpi_ops**ops=calloc(capacity?:1,sizeof(*ops));
	if(!ops){free(owners);return ENOMEM;}
	*count=0;
	for(size_t i=0;i<owner_count;i++)append_ops(ops,count,owners[i].ops);
	for(size_t i=0;i<acpi_dt_legacy_count;i++)append_ops(ops,count,acpi_dt_legacy_ops(i));
	free(owners);
	for(size_t i=1;i<*count;i++){
		const driver_acpi_ops*entry=ops[i];
		size_t j=i;
		while(j&&ops[j-1]->dt_order>entry->dt_order){
			ops[j]=ops[j-1];
			j--;
		}
		ops[j]=entry;
	}
	*result=ops;
	return 0;
}

int acpi_dt_services_init(acpi_dt_services*services){
	const driver_acpi_ops**ops;
	size_t count;
	int error=acpi_dt_collect_ops(&ops,&count);
	if(error)return error;
	for(size_t i=0;i<count;i++)if(ops[i]->dt_services)ops[i]->dt_services(services);
	free(ops);
	return 0;
}

int acpi_dt_collect_objects(acpi_dt_context*context,acpi_description_builder*builder,acpi_object_kind kind){
	const driver_acpi_ops**ops;
	size_t count;
	int error=acpi_dt_collect_ops(&ops,&count);
	if(error)return error;
	for(size_t i=0;i<count&&!error;i++)
		if(ops[i]->dt_objects)error=ops[i]->dt_objects(context,builder,kind);
	free(ops);
	return error;
}
