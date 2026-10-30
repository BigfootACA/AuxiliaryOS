/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/workqueue.h>

struct acpi_os_work{
	work_struct work;
	ACPI_OSD_EXEC_CALLBACK function;
	void*context;
};

static spinlock work_lock=spinlock_initiator;
static workqueue*acpi_workqueue;

static void acpi_os_work_run(work_struct*work){
	struct acpi_os_work*item=container_of(work,struct acpi_os_work,work);
	ACPI_OSD_EXEC_CALLBACK function=item->function;
	void*context=item->context;
	free(item);
	function(context);
}

ACPI_STATUS AcpiOsInitialize(void){
	workqueue*queue;
	spinlock_lock(&work_lock);
	if(acpi_workqueue){
		spinlock_unlock(&work_lock);
		return AE_OK;
	}
	spinlock_unlock(&work_lock);
	queue=alloc_ordered_workqueue("acpica",0);
	if(!queue)return AE_NO_MEMORY;
	spinlock_lock(&work_lock);
	if(!acpi_workqueue)acpi_workqueue=queue;
	else{
		spinlock_unlock(&work_lock);
		destroy_workqueue(queue);
		return AE_OK;
	}
	spinlock_unlock(&work_lock);
	return AE_OK;
}

ACPI_STATUS AcpiOsTerminate(void){
	workqueue*queue;
	spinlock_lock(&work_lock);
	queue=acpi_workqueue;
	acpi_workqueue=NULL;
	spinlock_unlock(&work_lock);
	if(queue)destroy_workqueue(queue);
	return AE_OK;
}

ACPI_STATUS AcpiOsExecute(
	ACPI_EXECUTE_TYPE type,ACPI_OSD_EXEC_CALLBACK function,void*context
){
	struct acpi_os_work*item;
	workqueue*queue;
	(void)type;
	if(!function)return AE_BAD_PARAMETER;
	spinlock_lock(&work_lock);
	queue=acpi_workqueue;
	spinlock_unlock(&work_lock);
	if(!queue)return AE_NOT_EXIST;
	if(!(item=zalloc(sizeof(*item))))return AE_NO_MEMORY;
	item->function=function;
	item->context=context;
	INIT_WORK(&item->work,acpi_os_work_run);
	if(!queue_work(queue,&item->work)){
		free(item);
		return AE_ERROR;
	}
	return AE_OK;
}

void AcpiOsWaitEventsComplete(void){
	workqueue*queue;
	spinlock_lock(&work_lock);
	queue=acpi_workqueue;
	spinlock_unlock(&work_lock);
	if(queue)flush_workqueue(queue);
}
