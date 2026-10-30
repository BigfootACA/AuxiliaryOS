/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<kernel/core/panic.h>
#include<kernel/core/log.h>

extern noreturn void panic(const char*format,...);

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char*format,...){
	va_list args;
	va_start(args,format);
	log_vprintf(LOG_INFO,format,args);
	va_end(args);
}

void AcpiOsVprintf(const char*format,va_list args){
	log_vprintf(LOG_INFO,format,args);
}

ACPI_STATUS AcpiOsGetLine(char*buffer,UINT32 length,UINT32*read){
	(void)buffer;
	(void)length;
	if(read)*read=0;
	return AE_NOT_IMPLEMENTED;
}

ACPI_STATUS AcpiOsSignal(UINT32 function,void*info){
	(void)info;
	if(function==ACPI_SIGNAL_FATAL)panic("ACPICA signalled a fatal firmware error");
	return AE_NOT_IMPLEMENTED;
}

ACPI_STATUS AcpiOsEnterSleep(UINT8 state,UINT32 rega_value,UINT32 regb_value){
	(void)state;
	(void)rega_value;
	(void)regb_value;
	return AE_NOT_IMPLEMENTED;
}

void AcpiOsRedirectOutput(void*destination){
	(void)destination;
}
