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
	/* Tasks which read this again once they are woken. */
	uint32_t waiters;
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

/*
 * ACPICA builds its mutexes from these too. The last reader of a reader/writer lock releases
 * the mutex the first one took, so a mutex cannot belong to the task which took it.
 */
ACPI_STATUS AcpiOsCreateSemaphore(UINT32 max_units,UINT32 initial_units,ACPI_SEMAPHORE*out){
	struct acpi_os_semaphore*semaphore;
	if(max_units==ACPI_NO_UNIT_LIMIT)max_units=UINT32_MAX;
	if(!out||initial_units>max_units)return AE_BAD_PARAMETER;
	*out=NULL;
	if(!(semaphore=zalloc(sizeof(*semaphore))))return AE_NO_MEMORY;
	spinlock_init(&semaphore->lock);
	semaphore->wait=wait_queue_initiator("acpica");
	semaphore->max_units=max_units;
	semaphore->units=initial_units;
	*out=semaphore;
	return AE_OK;
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE handle){
	struct acpi_os_semaphore*semaphore=acpi_os_semaphore(handle);
	if(!semaphore)return AE_BAD_PARAMETER;
	spinlock_lock(&semaphore->lock);
	if(semaphore->units!=semaphore->max_units||semaphore->waiters){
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
	bool block=timeout!=ACPI_DO_NOT_WAIT&&sched_can_block();
	int error=block?0:ETIMEDOUT;
	if(!semaphore||!units||units>semaphore->max_units)return AE_BAD_PARAMETER;
	spinlock_lock(&semaphore->lock);
	while(semaphore->units<units&&!error){
		semaphore->waiters++;
		spinlock_unlock(&semaphore->lock);
		error=wait_event_timeout(&semaphore->wait,semaphore->units>=units,wait_ms);
		spinlock_lock(&semaphore->lock);
		semaphore->waiters--;
	}
	if(semaphore->units>=units){
		semaphore->units-=units;
		error=0;
	}
	spinlock_unlock(&semaphore->lock);
	return acpi_os_error(error);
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
