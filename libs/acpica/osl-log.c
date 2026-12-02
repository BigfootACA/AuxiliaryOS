/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<kernel/core/panic.h>
#include<kernel/core/log.h>
#include<string.h>

extern noreturn void panic(const char*format,...);

static log_level acpi_level=LOG_DEBUG;

static log_level acpi_log_level(const char*format){
	if(!format)return acpi_level;
	if(!strncmp(format,"ACPI Error: ",sizeof("ACPI Error: ")-1U)||
		!strncmp(format,"ACPI Exception: ",sizeof("ACPI Exception: ")-1U)||
		!strncmp(format,"Firmware Error (ACPI): ",sizeof("Firmware Error (ACPI): ")-1U))
		acpi_level=LOG_ERROR;
	else if(!strncmp(format,"ACPI Warning: ",sizeof("ACPI Warning: ")-1U)||
		!strncmp(format,"Firmware Warning (ACPI): ",sizeof("Firmware Warning (ACPI): ")-1U))
		acpi_level=LOG_WARNING;
	log_level level=acpi_level;
	if(strchr(format,'\n'))acpi_level=LOG_DEBUG;
	return level;
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char*format,...){
	va_list args;
	va_start(args,format);
	log_vprintf(acpi_log_level(format),format,args);
	va_end(args);
}

void AcpiOsVprintf(const char*format,va_list args){
	log_vprintf(acpi_log_level(format),format,args);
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
