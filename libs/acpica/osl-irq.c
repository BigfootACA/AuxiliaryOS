/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<errno.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>

struct acpi_os_irq{
	UINT32 gsi;
	unsigned irq;
	ACPI_OSD_HANDLER service;
	void*context;
	struct acpi_os_irq*next;
};

static spinlock irq_lock=spinlock_initiator;
static struct acpi_os_irq*handlers;

static bool acpi_os_irq_dispatch(unsigned irq,void*arg){
	struct acpi_os_irq*handler=arg;
	(void)irq;
	return handler->service(handler->context)==ACPI_INTERRUPT_HANDLED;
}

static ACPI_STATUS acpi_os_irq_error(int error){
	switch(error){
		case 0:return AE_OK;
		case ENOMEM:return AE_NO_MEMORY;
		case EEXIST:return AE_ALREADY_EXISTS;
		case ENOENT:return AE_NOT_FOUND;
		case EINVAL:return AE_BAD_PARAMETER;
		default:return AE_ERROR;
	}
}

static unsigned acpi_os_translate_irq(UINT32 number){
	irq_domain*domain=irq_get_primary_domain();
	unsigned irq=IRQ_SPURIOUS;
	if(domain)irq=irq_find_mapping_hierarchy(domain,number);
	return irq==IRQ_SPURIOUS?number:irq;
}

ACPI_STATUS AcpiOsInstallInterruptHandler(
	UINT32 number,ACPI_OSD_HANDLER service,void*context
){
	struct acpi_os_irq*handler;
	int error;
	if(!service||number>=IRQ_COUNT)return AE_BAD_PARAMETER;
	spinlock_lock(&irq_lock);
	for(handler=handlers;handler;handler=handler->next)
		if(handler->gsi==number&&handler->service==service&&handler->context==context){
			spinlock_unlock(&irq_lock);
			return AE_ALREADY_EXISTS;
		}
	spinlock_unlock(&irq_lock);
	if(!(handler=zalloc(sizeof(*handler))))return AE_NO_MEMORY;
	handler->gsi=number;
	handler->irq=acpi_os_translate_irq(number);
	handler->service=service;
	handler->context=context;
	if((error=irq_register(handler->irq,acpi_os_irq_dispatch,handler,"acpi"))){
		free(handler);
		return acpi_os_irq_error(error);
	}
	spinlock_lock(&irq_lock);
	handler->next=handlers;
	handlers=handler;
	spinlock_unlock(&irq_lock);
	return AE_OK;
}

ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 number,ACPI_OSD_HANDLER service){
	struct acpi_os_irq**link,*handler;
	spinlock_lock(&irq_lock);
	for(link=&handlers;(handler=*link);link=&handler->next)
		if(handler->gsi==number&&handler->service==service)break;
	if(!handler){
		spinlock_unlock(&irq_lock);
		return AE_NOT_EXIST;
	}
	*link=handler->next;
	spinlock_unlock(&irq_lock);
	irq_unregister_handler(handler->irq,acpi_os_irq_dispatch,handler);
	free(handler);
	return AE_OK;
}
