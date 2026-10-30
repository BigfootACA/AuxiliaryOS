/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>

UINT64 AcpiOsGetTimer(void){
	uint64_t frequency=timer_read_freq(),tick=timer_read_tick();
	if(!frequency)return 0;
	/* ACPICA's timer unit is 100 ns, or ten million ticks per second. */
	return tick/frequency*10000000+(tick%frequency)*10000000/frequency;
}

void AcpiOsStall(UINT32 microseconds){
	while(microseconds){
		uint32_t chunk=MIN(microseconds,1000000U);
		usleep(chunk);
		microseconds-=chunk;
	}
}

void AcpiOsSleep(UINT64 milliseconds){
	if(!milliseconds)return;
	if(!sched_can_block()){
		log_error("ACPICA sleeping delay requested without a sleepable task");
		return;
	}
	task_msleep(milliseconds);
}
