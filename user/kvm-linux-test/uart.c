/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vmm.h"
#include<sys/ioctl.h>
#include<errno.h>
#include<signal.h>
#include<time.h>
#include<unistd.h>
#include<stdio.h>
#include<string.h>

typedef enum uart_register{
	UART_DATA=0x000,
	UART_STATUS=0x004,
	UART_FLAGS=0x018,
	UART_INTEGER_BAUD=0x024,
	UART_FRACTIONAL_BAUD=0x028,
	UART_LINE_CONTROL=0x02c,
	UART_CONTROL=0x030,
	UART_FIFO_LEVEL=0x034,
	UART_MASK=0x038,
	UART_RAW=0x03c,
	UART_MASKED=0x040,
	UART_CLEAR=0x044,
	UART_PID0=0xfe0,
	UART_PID1=0xfe4,
	UART_PID2=0xfe8,
	UART_PID3=0xfec,
	UART_CID0=0xff0,
	UART_CID1=0xff4,
	UART_CID2=0xff8,
	UART_CID3=0xffc,
}uart_register;

#define UART_ENABLED 1U
#define UART_TX_ENABLED (1U<<8)
#define UART_TX_IRQ (1U<<5)
#define UART_FIFO_ENABLED (1U<<4)
#define UART_CLOCK UINT64_C(24000000)

void vmm_uart_initialize(vmm_machine*machine){
	/* The boot-console contract starts with a configured1152008N1 UART. */
	machine->uart_regs[UART_CONTROL/4]=UART_ENABLED|UART_TX_ENABLED|(1U<<9);
	machine->uart_regs[UART_INTEGER_BAUD/4]=13;
	machine->uart_regs[UART_FRACTIONAL_BAUD/4]=1;
	machine->uart_regs[UART_LINE_CONTROL/4]=0x70;
}

static unsigned capacity(const vmm_machine*machine){
	return machine->uart_regs[UART_LINE_CONTROL/4]&UART_FIFO_ENABLED?sizeof(machine->uart_fifo):1;
}

static uint32_t raw_interrupt(const vmm_machine*machine){
	uint32_t control=machine->uart_regs[UART_CONTROL/4];
	if((control&(UART_ENABLED|UART_TX_ENABLED))!=(UART_ENABLED|UART_TX_ENABLED))return 0;
	static const unsigned eighths[]={1,2,4,6,7};
	unsigned level=machine->uart_regs[UART_FIFO_LEVEL/4]&7;
	if(level>=sizeof(eighths)/sizeof(*eighths))level=0;
	return machine->uart_count<=capacity(machine)*eighths[level]/8?UART_TX_IRQ:0;
}

static int update_interrupt(vmm_machine*machine){
	bool level=!!(raw_interrupt(machine)&machine->uart_regs[UART_MASK/4]);
	if(level==machine->uart_level)return 0;
	struct kvm_irq_level request={.irq=(KVM_ARM_IRQ_TYPE_SPI<<KVM_ARM_IRQ_TYPE_SHIFT)|GUEST_UART_IRQ,.level=level};
	int result=ioctl(machine->fd,KVM_IRQ_LINE,&request);
	if(!result){
		machine->uart_level=level;
		if(level)machine->uart_assertions++;
	}
	return result;
}

static uint64_t now_ns(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now))return 0;
	return (uint64_t)now.tv_sec*1000000000+now.tv_nsec;
}

static void transmit(vmm_machine*machine){
	unsigned value=machine->uart_fifo[machine->uart_head];
	machine->uart_head=(machine->uart_head+1)%sizeof(machine->uart_fifo);
	machine->uart_count--;
	machine->uart_bytes++;
	putchar(value);
	if(value=='\n')fflush(stdout);
}

static uint64_t drain(vmm_machine*machine,uint64_t now){
	if(!machine->uart_count){
		machine->uart_progress=now;
		return 0;
	}
	uint32_t control=machine->uart_regs[UART_CONTROL/4];
	if((control&(UART_ENABLED|UART_TX_ENABLED))!=(UART_ENABLED|UART_TX_ENABLED)){
		machine->uart_progress=now;
		return 0;
	}
	uint32_t line=machine->uart_regs[UART_LINE_CONTROL/4];
	unsigned frame=1+5+((line>>5)&3)+((line&(1U<<3))?2:1)+!!(line&(1U<<1));
	uint64_t divisor=(machine->uart_regs[UART_INTEGER_BAUD/4]&0xffff)*64+(machine->uart_regs[UART_FRACTIONAL_BAUD/4]&63);
	if(!divisor)return 0;
	uint64_t period=(divisor*frame*1000000000+UART_CLOCK*4-1)/(UART_CLOCK*4);
	if(!period)period=1;
	while(machine->uart_count&&now-machine->uart_progress>=period){
		transmit(machine);
		machine->uart_progress+=period;
	}
	return machine->uart_count?machine->uart_progress+period:0;
}

static void*transmitter(void*argument){
	vmm_machine*machine=argument;
	pthread_mutex_lock(&machine->uart_lock);
	while(!machine->uart_stopping){
		uint64_t next=drain(machine,now_ns());
		if(update_interrupt(machine)){
			fprintf(stderr,"FAIL: UART IRQ update errno%d\n",errno);
			vmm_stop(machine,VMM_FAILED);
			machine->uart_stopping=true;
			break;
		}
		if(next){
			struct timespec deadline={.tv_sec=next/1000000000,.tv_nsec=next%1000000000};
			pthread_cond_timedwait(&machine->uart_wake,&machine->uart_lock,&deadline);
		}else pthread_cond_wait(&machine->uart_wake,&machine->uart_lock);
	}
	/* The VM has stopped. Flush its final diagnostic bytes before teardown. */
	while(machine->uart_count)transmit(machine);
	pthread_mutex_unlock(&machine->uart_lock);
	return NULL;
}

int vmm_uart_start(vmm_machine*machine){
	pthread_condattr_t attribute;
	int result=pthread_condattr_init(&attribute);
	if(result){
		errno=result;
		return -1;
	}
	result=pthread_condattr_setclock(&attribute,CLOCK_MONOTONIC);
	if(!result)result=pthread_cond_init(&machine->uart_wake,&attribute);
	pthread_condattr_destroy(&attribute);
	if(result){
		errno=result;
		return -1;
	}
	result=pthread_create(&machine->uart_thread,NULL,transmitter,machine);
	if(result)pthread_cond_destroy(&machine->uart_wake);
	if(result)errno=result;
	return result?-1:0;
}

void vmm_uart_stop(vmm_machine*machine){
	pthread_mutex_lock(&machine->uart_lock);
	machine->uart_stopping=true;
	pthread_cond_signal(&machine->uart_wake);
	pthread_mutex_unlock(&machine->uart_lock);
	if(pthread_join(machine->uart_thread,NULL))_exit(1);
	pthread_cond_destroy(&machine->uart_wake);
}

int vmm_uart(vmm_machine*machine,struct kvm_run*run){
	uint64_t address=run->mmio.phys_addr;
	unsigned size=run->mmio.len;
	if(address<GUEST_UART||address>=GUEST_UART+4096||(size!=1&&size!=2&&size!=4)||((address-GUEST_UART)&3)){
		errno=ENXIO;
		return -1;
	}
	int error=pthread_mutex_lock(&machine->uart_lock);
	if(error){
		errno=error;
		return -1;
	}
	unsigned offset=address-GUEST_UART;
	uint64_t now=now_ns();
	drain(machine,now);
	uint32_t value=0;
	memcpy(&value,run->mmio.data,size);
	if(run->mmio.is_write){
		switch((uart_register)offset){
			case UART_FLAGS:case UART_RAW:case UART_MASKED:break;
			case UART_CLEAR:case UART_STATUS:break; /* TX/RX flags are level-sensitive. */
			case UART_DATA:
				if(machine->uart_count>=capacity(machine))break;
				if(!machine->uart_count)machine->uart_progress=now;
				machine->uart_fifo[(machine->uart_head+machine->uart_count)%sizeof(machine->uart_fifo)]=value;
				machine->uart_count++;
				break;
			default:machine->uart_regs[offset/4]=value;break;
		}
	}else{
		value=machine->uart_regs[offset/4];
		switch((uart_register)offset){
			case UART_FLAGS:
				value=1U<<4;
				if(machine->uart_count)value|=1U<<3;else value|=1U<<7;
				if(machine->uart_count>=capacity(machine))value|=1U<<5;
				break;
			case UART_RAW:value=raw_interrupt(machine);break;
			case UART_MASKED:value=raw_interrupt(machine)&machine->uart_regs[UART_MASK/4];break;
			case UART_PID0:value=0x11;break;
			case UART_PID1:value=0x10;break;
			case UART_PID2:value=0x14;break;
			case UART_PID3:value=0;break;
			case UART_CID0:value=0x0d;break;
			case UART_CID1:value=0xf0;break;
			case UART_CID2:value=0x05;break;
			case UART_CID3:value=0xb1;break;
			default:break;
		}
		memset(run->mmio.data,0,sizeof(run->mmio.data));
		memcpy(run->mmio.data,&value,size);
	}
	int result=update_interrupt(machine);
	if(run->mmio.is_write)pthread_cond_signal(&machine->uart_wake);
	pthread_mutex_unlock(&machine->uart_lock);
	return result;
}
