/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<errno.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>

struct acpi_os_lock{
	spinlock lock;
};

struct acpi_os_semaphore{
	spinlock lock;
	wait_queue wait;
	uint32_t max_units;
	uint32_t units;
	ACPI_THREAD_ID owner;
	uint32_t recursion;
	bool mutex;
};

static ACPI_STATUS acpi_os_error(int error){
	switch(error){
		case 0:return AE_OK;
		case ENOMEM:return AE_NO_MEMORY;
		case EINVAL:return AE_BAD_PARAMETER;
		case ETIMEDOUT:return AE_TIME;
		case EEXIST:return AE_ALREADY_EXISTS;
		case ENODEV:return AE_NOT_EXIST;
		default:return AE_ERROR;
	}
}

static struct acpi_os_semaphore*acpi_os_semaphore(ACPI_SEMAPHORE handle){
	return handle;
}

ACPI_THREAD_ID AcpiOsGetThreadId(void){
	task*current=task_current();
	return current?(ACPI_THREAD_ID)current->pid:1;
}

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK*out){
	struct acpi_os_lock*lock;
	if(!out)return AE_BAD_PARAMETER;
	*out=NULL;
	if(!(lock=zalloc(sizeof(*lock))))return AE_NO_MEMORY;
	spinlock_init(&lock->lock);
	*out=lock;
	return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK handle){
	free(handle);
}

ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK handle){
	struct acpi_os_lock*lock=handle;
	if(!lock)return 0;
	return spinlock_lock_irqsave(&lock->lock);
}

void AcpiOsReleaseLock(ACPI_SPINLOCK handle,ACPI_CPU_FLAGS flags){
	struct acpi_os_lock*lock=handle;
	if(lock)spinlock_unlock_irqrestore(&lock->lock,flags);
}

static ACPI_STATUS acpi_os_new_semaphore(
	UINT32 max_units,UINT32 initial_units,ACPI_SEMAPHORE*out,bool mutex
){
	struct acpi_os_semaphore*semaphore;
	if(!out||initial_units>max_units)return AE_BAD_PARAMETER;
	*out=NULL;
	if(!(semaphore=zalloc(sizeof(*semaphore))))return AE_NO_MEMORY;
	spinlock_init(&semaphore->lock);
	semaphore->wait=wait_queue_initiator("acpica");
	semaphore->max_units=max_units;
	semaphore->units=initial_units;
	semaphore->mutex=mutex;
	*out=semaphore;
	return AE_OK;
}

ACPI_STATUS AcpiOsCreateSemaphore(UINT32 max_units,UINT32 initial_units,ACPI_SEMAPHORE*out){
	if(max_units==ACPI_NO_UNIT_LIMIT)max_units=UINT32_MAX;
	return acpi_os_new_semaphore(max_units,initial_units,out,false);
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE handle){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	if(!semaphore)return AE_BAD_PARAMETER;
	spinlock_lock(&semaphore->lock);
	if(semaphore->units!=semaphore->max_units){
		spinlock_unlock(&semaphore->lock);
		return AE_ERROR;
	}
	spinlock_unlock(&semaphore->lock);
	free(semaphore);
	return AE_OK;
}

ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE handle,UINT32 units,UINT16 timeout){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	uint64_t wait_ms=timeout==ACPI_WAIT_FOREVER?0:timeout;
	int error=0;
	if(!semaphore||!units||units>semaphore->max_units)return AE_BAD_PARAMETER;
	for(;;){
		spinlock_lock(&semaphore->lock);
		if(semaphore->units>=units){
			if(semaphore->mutex){
				ACPI_THREAD_ID current=AcpiOsGetThreadId();
				if(semaphore->owner==current){
					semaphore->recursion++;
					spinlock_unlock(&semaphore->lock);
					return AE_OK;
				}
				if(semaphore->owner){
					spinlock_unlock(&semaphore->lock);
					return AE_ACQUIRE_DEADLOCK;
				}
				semaphore->owner=current;
				semaphore->recursion=1;
			}
			semaphore->units-=units;
			spinlock_unlock(&semaphore->lock);
			return AE_OK;
		}
		spinlock_unlock(&semaphore->lock);
		if(timeout==ACPI_DO_NOT_WAIT)return AE_TIME;
		if(!sched_can_block())return AE_TIME;
		error=wait_event_timeout(&semaphore->wait,semaphore->units>=units,wait_ms);
		if(error==ETIMEDOUT)return AE_TIME;
		if(error)return acpi_os_error(error);
	}
}

ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE handle,UINT32 units){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	if(!semaphore||!units)return AE_BAD_PARAMETER;
	spinlock_lock(&semaphore->lock);
	if(units>semaphore->max_units-semaphore->units){
		spinlock_unlock(&semaphore->lock);
		return AE_LIMIT;
	}
	semaphore->units+=units;
	wait_queue_wake_all(&semaphore->wait);
	spinlock_unlock(&semaphore->lock);
	return AE_OK;
}

ACPI_STATUS AcpiOsCreateMutex(ACPI_MUTEX*out){
	return acpi_os_new_semaphore(1,1,out,true);
}

void AcpiOsDeleteMutex(ACPI_MUTEX handle){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	if(semaphore&&semaphore->units==1&&!semaphore->owner)free(semaphore);
}

ACPI_STATUS AcpiOsAcquireMutex(ACPI_MUTEX handle,UINT16 timeout){
	return AcpiOsWaitSemaphore(handle,1,timeout);
}

void AcpiOsReleaseMutex(ACPI_MUTEX handle){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	if(!semaphore)return;
	spinlock_lock(&semaphore->lock);
	if(semaphore->owner!=AcpiOsGetThreadId()||!semaphore->recursion){
		spinlock_unlock(&semaphore->lock);
		return;
	}
	if(!--semaphore->recursion){
		semaphore->owner=0;
		semaphore->units=1;
		wait_queue_wake_all(&semaphore->wait);
	}
	spinlock_unlock(&semaphore->lock);
}
