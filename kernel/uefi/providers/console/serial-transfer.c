/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include<kernel/time/timer.h>

#define EFI_SERIAL_TRANSFER_CHUNK 512U
#define EFI_SERIAL_USEC_PER_MSEC 1000U
#define EFI_SERIAL_USEC_PER_SEC 1000000U
#define EFI_SERIAL_CANCEL_CHECK_MS 20U

static bool buffer_valid(mm_struct*mm,uintn_t address,size_t bytes,uint32_t prot){
	if(!mm||!address||address<VIRT_USER_START||bytes>VIRT_USER_END||address>VIRT_USER_END-bytes)return false;
	uintn_t end=address+bytes;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l&&address<end;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->end<=address)continue;
		if(area->start>address||(area->prot&prot)!=prot)break;
		address=MIN(end,area->end);
	}
	spinlock_unlock(&mm->lock);
	return address==end;
}

static bool now_usec(uint64_t*now){
	timespec time;
	if(!timer_read_timespec(&time)||time.tv_sec<0||time.tv_sec>UINT64_MAX/EFI_SERIAL_USEC_PER_SEC)return false;
	*now=(uint64_t)time.tv_sec*EFI_SERIAL_USEC_PER_SEC+(uint64_t)time.tv_nsec/EFI_SERIAL_USEC_PER_MSEC;
	return true;
}

static uint64_t next_deadline(uint64_t now,uint32_t timeout){
	if(now>UINT64_MAX-timeout)return UINT64_MAX;
	return now+timeout;
}

static int loop_transfer(efi_console_device*device,bool write,uint8_t*buffer,size_t bytes,size_t*done){
	size_t available=write?EFI_CONSOLE_SERIAL_LOOP_CAPACITY-device->serial_loop_count:device->serial_loop_count;
	*done=MIN(bytes,available);
	for(size_t i=0;i<*done;i++){
		if(write){
			size_t position=(device->serial_loop_head+device->serial_loop_count)%EFI_CONSOLE_SERIAL_LOOP_CAPACITY;
			device->serial_loop[position]=buffer[i];
			device->serial_loop_count++;
		}else{
			buffer[i]=device->serial_loop[device->serial_loop_head];
			device->serial_loop_head=(device->serial_loop_head+1)%EFI_CONSOLE_SERIAL_LOOP_CAPACITY;
			device->serial_loop_count--;
		}
	}
	return *done?0:EAGAIN;
}

efi_status efi_console_serial_transfer(efi_console_device*device,bool write,const uint64_t*args){
	mm_struct*mm=device->state->domain->mm;
	uintn_t requested=0,done=0;
	uint8_t buffer[EFI_SERIAL_TRANSFER_CHUNK];
	uint64_t now=0,deadline=0;
	efi_status status=EFI_SUCCESS;
	if(!efi_service_protocol_output(mm,args[1],sizeof(requested))||mm_copy_from_user(mm,&requested,args[1],sizeof(requested)))
		return EFI_INVALID_PARAMETER;
	if(!buffer_valid(mm,args[2],requested,write?VM_READ:VM_WRITE))return EFI_INVALID_PARAMETER;
	if(!requested)return EFI_SUCCESS;
	if(!now_usec(&now))return EFI_DEVICE_ERROR;
	deadline=next_deadline(now,device->serial_mode.timeout);
	while(done<requested){
		if(!device->present||!efi_event_live(device->state->domain)){
			status=EFI_DEVICE_ERROR;
			break;
		}
		size_t bytes=MIN(requested-done,sizeof(buffer)),transferred=0;
		if(write&&mm_copy_from_user(mm,buffer,args[2]+done,bytes)){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		bool loop=device->serial_control&EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE;
		int r;
		if(loop)r=loop_transfer(device,write,buffer,bytes,&transferred);
		else if(write)r=tty_endpoint_write(device->endpoint,true,buffer,bytes,&transferred);
		else r=tty_rx_read(device->serial_rx,buffer,bytes,&transferred);
		if(!write&&transferred&&mm_copy_to_user(mm,args[2]+done,buffer,transferred)){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		done+=transferred;
		if(r&&r!=EAGAIN){
			status=EFI_DEVICE_ERROR;
			break;
		}
		if(done==requested)break;
		if(!now_usec(&now)){
			status=EFI_DEVICE_ERROR;
			break;
		}
		if(transferred){
			deadline=next_deadline(now,device->serial_mode.timeout);
			continue;
		}
		if(now>=deadline){
			status=EFI_TIMEOUT;
			break;
		}
		uint64_t remaining=deadline-now;
		uint64_t milliseconds=remaining/EFI_SERIAL_USEC_PER_MSEC+(remaining%EFI_SERIAL_USEC_PER_MSEC!=0);
		if(!write&&!loop)r=tty_rx_wait(device->serial_rx,MIN(milliseconds,EFI_SERIAL_CANCEL_CHECK_MS));
		else r=task_msleep_interruptible(MIN(milliseconds,1U));
		if(r&&r!=ETIMEDOUT){
			status=EFI_DEVICE_ERROR;
			break;
		}
	}
	if(mm_copy_to_user(mm,args[1],&done,sizeof(done)))return EFI_INVALID_PARAMETER;
	return status;
}
