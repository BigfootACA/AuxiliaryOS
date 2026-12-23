/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"

typedef struct serial_control_mapping{
	serial_control kernel;
	uint32_t efi;
}serial_control_mapping;

static const serial_control_mapping control_mapping[]={
	{SERIAL_CONTROL_DTR,EFI_SERIAL_DATA_TERMINAL_READY},
	{SERIAL_CONTROL_RTS,EFI_SERIAL_REQUEST_TO_SEND},
	{SERIAL_CONTROL_CTS,EFI_SERIAL_CLEAR_TO_SEND},
	{SERIAL_CONTROL_DSR,EFI_SERIAL_DATA_SET_READY},
	{SERIAL_CONTROL_RI,EFI_SERIAL_RING_INDICATE},
	{SERIAL_CONTROL_DCD,EFI_SERIAL_CARRIER_DETECT},
	{SERIAL_CONTROL_INPUT_EMPTY,EFI_SERIAL_INPUT_BUFFER_EMPTY},
	{SERIAL_CONTROL_OUTPUT_EMPTY,EFI_SERIAL_OUTPUT_BUFFER_EMPTY},
	{SERIAL_CONTROL_HARDWARE_LOOPBACK,EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE},
	{SERIAL_CONTROL_HARDWARE_FLOW,EFI_SERIAL_HARDWARE_FLOW_CONTROL_ENABLE},
};

#define EFI_SERIAL_SETTABLE_CONTROL (EFI_SERIAL_DATA_TERMINAL_READY|EFI_SERIAL_REQUEST_TO_SEND|\
	EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE|EFI_SERIAL_HARDWARE_FLOW_CONTROL_ENABLE)

uint32_t efi_console_serial_control_from_kernel(uint32_t control){
	uint32_t result=0;
	for(size_t i=0;i<ARRAY_SIZE(control_mapping);i++)if(control&control_mapping[i].kernel)result|=control_mapping[i].efi;
	return result;
}

uint32_t efi_console_serial_control_to_kernel(uint32_t control){
	uint32_t result=0;
	for(size_t i=0;i<ARRAY_SIZE(control_mapping);i++)if(control&control_mapping[i].efi)result|=control_mapping[i].kernel;
	return result;
}

void efi_console_serial_mirror(efi_console_device*device){
	efi_console_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->serial_mode=device->serial_mode;
	const uart_device_path uart={
		.header={MESSAGING_DEVICE_PATH,MSG_UART_DP,sizeof(uart_device_path)},
		.baud_rate=device->serial_mode.baud_rate,
		.data_bits=device->serial_mode.data_bits,
		.parity=device->serial_mode.parity,
		.stop_bits=device->serial_mode.stop_bits,
	};
	const efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)};
	memcpy(backing->path+device->serial_path_offset,&uart,sizeof(uart));
	memcpy(backing->path+device->serial_path_offset+sizeof(uart),&end,sizeof(end));
}

static void apply_configuration(efi_console_device*device,const serial_configuration*configuration){
	device->serial_mode.control_mask=efi_console_serial_control_from_kernel(configuration->control_mask)|
		EFI_SERIAL_INPUT_BUFFER_EMPTY|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE;
	device->serial_mode.baud_rate=configuration->baud_rate;
	device->serial_mode.receive_fifo_depth=configuration->receive_fifo_depth;
	device->serial_mode.data_bits=configuration->data_bits;
	switch(configuration->parity){
		case SERIAL_PARITY_DEFAULT:device->serial_mode.parity=parity_default;break;
		case SERIAL_PARITY_NONE:device->serial_mode.parity=parity_no;break;
		case SERIAL_PARITY_EVEN:device->serial_mode.parity=parity_even;break;
		case SERIAL_PARITY_ODD:device->serial_mode.parity=parity_odd;break;
		case SERIAL_PARITY_MARK:device->serial_mode.parity=parity_mark;break;
		case SERIAL_PARITY_SPACE:device->serial_mode.parity=parity_space;break;
	}
	switch(configuration->stop_bits){
		case SERIAL_STOP_DEFAULT:device->serial_mode.stop_bits=stop_bits_default;break;
		case SERIAL_STOP_ONE:device->serial_mode.stop_bits=stop_bits_one;break;
		case SERIAL_STOP_ONE_HALF:device->serial_mode.stop_bits=stop_bits_one_five;break;
		case SERIAL_STOP_TWO:device->serial_mode.stop_bits=stop_bits_two;break;
	}
	efi_console_serial_mirror(device);
}

int efi_console_serial_refresh(efi_console_device*device){
	serial_configuration configuration;
	if(!device->serial_supported)return 0;
	mutex_lock_uninterruptible(&device->serial_lock);
	int r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_GET_CONFIGURATION,NULL,&configuration,NULL);
	if(!r)apply_configuration(device,&configuration);
	mutex_unlock(&device->serial_lock);
	return r;
}

int efi_console_serial_publish(efi_console_device*device){
	serial_configuration configuration;
	uint32_t control=0;
	if(device->source!=EFI_CONSOLE_SOURCE_TTY||!device->record.input||!device->record.output)return 0;
	if(device->serial_supported)return efi_console_serial_refresh(device);
	int r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_GET_CONFIGURATION,NULL,&configuration,NULL);
	if(r==ENODATA){
		const serial_configuration defaults={0};
		r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_SET_CONFIGURATION,&defaults,&configuration,NULL);
	}
	if(r==ENOTSUP||r==ENOENT)return 0;
	if(r)return r;
	r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_GET_HARDWARE_CONTROL,NULL,NULL,&control);
	if(r==ENOTSUP)return 0;
	if(r)return r;
	if(!(device->serial_loop=malloc(EFI_CONSOLE_SERIAL_LOOP_CAPACITY)))return ENOMEM;
	r=tty_rx_subscribe(device->endpoint,EFI_CONSOLE_RAW_CAPACITY,NULL,NULL,&device->serial_rx);
	if(r)goto failed;
	device->serial_address=device->backing+offsetof(efi_console_backing,serial);
	device->serial_mode.timeout=EFI_CONSOLE_SERIAL_DEFAULT_TIMEOUT;
	device->serial_control=efi_console_serial_control_from_kernel(control)&EFI_SERIAL_SETTABLE_CONTROL;
	apply_configuration(device,&configuration);
	efi_console_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->serial=(efi_serial_io_protocol){
		.revision=EFI_SERIAL_IO_PROTOCOL_REVISION2,
		.reset=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_RESET),
		.set_attrs=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_SET_ATTRIBUTES),
		.set_control=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_SET_CONTROL),
		.get_control=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_GET_CONTROL),
		.write=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_WRITE),
		.read=(void*)efi_console_stub(device->state,EFI_CONSOLE_SERIAL_READ),
		.mode=(void*)(device->backing+offsetof(efi_console_backing,serial_mode)),
		.device_type_guid=NULL,
	};
	efi_protocol_binding pair={gEfiSerialIoProtocolGuid,device->serial_address};
	efi_status status=efi_protocol_install_many(device->state->domain,&device->handle,&pair,1,false,true,NULL,NULL);
	if(status!=EFI_SUCCESS){
		r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
		goto failed;
	}
	device->serial_supported=true;
	return 0;
failed:
	if(device->serial_rx)tty_rx_unsubscribe(device->serial_rx);
	device->serial_rx=NULL;
	free(device->serial_loop);
	device->serial_loop=NULL;
	device->serial_address=0;
	return r;
}

static efi_status set_attributes(efi_console_device*device,const uint64_t*args){
	serial_configuration requested={
		.baud_rate=args[1],
		.receive_fifo_depth=(uint32_t)args[2],
		.data_bits=(uint8_t)args[5],
	};
	serial_configuration actual;
	switch((efi_parity_type)(uint32_t)args[4]){
		case parity_default:requested.parity=SERIAL_PARITY_DEFAULT;break;
		case parity_no:requested.parity=SERIAL_PARITY_NONE;break;
		case parity_even:requested.parity=SERIAL_PARITY_EVEN;break;
		case parity_odd:requested.parity=SERIAL_PARITY_ODD;break;
		case parity_mark:requested.parity=SERIAL_PARITY_MARK;break;
		case parity_space:requested.parity=SERIAL_PARITY_SPACE;break;
		default:return EFI_INVALID_PARAMETER;
	}
	switch((efi_stop_bits_type)(uint32_t)args[6]){
		case stop_bits_default:requested.stop_bits=SERIAL_STOP_DEFAULT;break;
		case stop_bits_one:requested.stop_bits=SERIAL_STOP_ONE;break;
		case stop_bits_one_five:requested.stop_bits=SERIAL_STOP_ONE_HALF;break;
		case stop_bits_two:requested.stop_bits=SERIAL_STOP_TWO;break;
		default:return EFI_INVALID_PARAMETER;
	}
	int r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_SET_CONFIGURATION,&requested,&actual,NULL);
	if(r==EINVAL||r==ENOTSUP||r==ERANGE)return EFI_INVALID_PARAMETER;
	if(r)return EFI_DEVICE_ERROR;
	device->serial_mode.timeout=(uint32_t)args[3]?:EFI_CONSOLE_SERIAL_DEFAULT_TIMEOUT;
	apply_configuration(device,&actual);
	return EFI_SUCCESS;
}

static efi_status set_control(efi_console_device*device,uint32_t control){
	uint32_t allowed=device->serial_mode.control_mask&EFI_SERIAL_SETTABLE_CONTROL;
	if(control&~allowed)return EFI_UNSUPPORTED;
	uint32_t hardware=efi_console_serial_control_to_kernel(control);
	int r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_SET_HARDWARE_CONTROL,NULL,NULL,&hardware);
	if(r==EINVAL||r==ENOTSUP)return EFI_UNSUPPORTED;
	if(r)return EFI_DEVICE_ERROR;
	if((device->serial_control^control)&EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE)
		device->serial_loop_head=device->serial_loop_count=0;
	device->serial_control=control;
	return EFI_SUCCESS;
}

static efi_status get_control(efi_console_device*device,uintn_t output){
	uint32_t physical,control;
	mm_struct*mm=device->state->domain->mm;
	if(!efi_service_protocol_output(mm,output,sizeof(control)))return EFI_INVALID_PARAMETER;
	int r=efi_console_serial_backend(device,EFI_CONSOLE_SERIAL_GET_HARDWARE_CONTROL,NULL,NULL,&physical);
	if(r)return EFI_DEVICE_ERROR;
	control=efi_console_serial_control_from_kernel(physical);
	if(device->serial_control&EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE){
		control|=EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE|EFI_SERIAL_OUTPUT_BUFFER_EMPTY;
		control&=~EFI_SERIAL_INPUT_BUFFER_EMPTY;
		if(!device->serial_loop_count)control|=EFI_SERIAL_INPUT_BUFFER_EMPTY;
	}else{
		tty_rx_state state;
		if(tty_rx_status(device->serial_rx,&state)||state.disconnected)return EFI_DEVICE_ERROR;
		/* Read takes only what has reached this subscription. */
		control|=EFI_SERIAL_INPUT_BUFFER_EMPTY;
		if(state.available)control&=~EFI_SERIAL_INPUT_BUFFER_EMPTY;
	}
	if(mm_copy_to_user(mm,output,&control,sizeof(control)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

efi_status efi_console_serial(efi_console_device*device,efi_console_method method,const uint64_t*args){
	efi_status status=EFI_UNSUPPORTED;
	if(!device->serial_supported)return EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&device->serial_lock);
	if(!device->present||!efi_event_live(device->state->domain)){
		status=EFI_DEVICE_ERROR;
		goto done;
	}
	switch(method){
		case EFI_CONSOLE_SERIAL_SET_ATTRIBUTES:status=set_attributes(device,args);break;
		case EFI_CONSOLE_SERIAL_SET_CONTROL:status=set_control(device,(uint32_t)args[1]);break;
		case EFI_CONSOLE_SERIAL_GET_CONTROL:status=get_control(device,args[1]);break;
		case EFI_CONSOLE_SERIAL_READ:status=efi_console_serial_transfer(device,false,args);break;
		case EFI_CONSOLE_SERIAL_WRITE:status=efi_console_serial_transfer(device,true,args);break;
		case EFI_CONSOLE_SERIAL_RESET:{
			uint64_t defaults[7]={0};
			status=set_attributes(device,defaults);
			if(status!=EFI_SUCCESS)break;
			status=set_control(device,0);
			if(status!=EFI_SUCCESS)break;
			device->serial_loop_head=device->serial_loop_count=0;
			status=tty_rx_reset(device->serial_rx)?EFI_DEVICE_ERROR:EFI_SUCCESS;
			break;
		}
		default:break;
	}
done:
	efi_console_serial_mirror(device);
	mutex_unlock(&device->serial_lock);
	return status;
}
