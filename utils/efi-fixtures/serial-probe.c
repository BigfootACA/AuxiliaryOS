/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"serial-contract.h"

serial_probe_context serial_probe={
	.phase=L"initialization",
	.failure=L"unexpected service status",
	.actual=EFI_COMPROMISED_DATA,
	.expected=EFI_SUCCESS,
};
static const efi_guid serial_guid=EFI_SERIAL_IO_PROTOCOL_GUID;
static const efi_guid input_guid=EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID;
static const efi_guid output_guid=EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid tty_path_guid={0x62975E3F,0xF169,0x4E9D,{0xA0,0xD6,0x63,0xF3,0x01,0x4E,0xB2,0x98}};

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

bool serial_status(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	serial_probe.actual=actual;
	serial_probe.expected=expected;
	serial_probe.failure=L"unexpected service status";
	return false;
}

bool serial_valid(bool condition,const char16*message){
	if(condition)return true;
	serial_probe.actual=EFI_COMPROMISED_DATA;
	serial_probe.expected=EFI_SUCCESS;
	serial_probe.failure=message;
	return false;
}

static bool guid_equal(const void*left,const efi_guid*right){
	const uint8_t*a=(const void*)left,*b=(const void*)right;
	for(size_t i=0;i<sizeof(efi_guid);i++)if(a[i]!=b[i])return false;
	return true;
}

static bool select_console(void){
	serial_probe.phase=L"select real console TTY SerialIo with TextIn/TextOut on the same handle";
	efi_device_path_protocol*standard_path=NULL;
	efi_status status=serial_probe.boot->handle_proto(serial_probe.system->con_stdin_handle,&path_guid,(void**)&standard_path);
	if(!serial_status(status,EFI_SUCCESS))return false;
	serial_console_path*standard=(void*)standard_path;
	bool standard_tty=standard&&standard->header.type==HARDWARE_DEVICE_PATH&&standard->header.sub_type==HW_VENDOR_DP&&
		standard->header.length>=sizeof(*standard)&&guid_equal((uint8_t*)standard+offsetof(serial_console_path,guid),&tty_path_guid);
	if(!serial_valid(standard_tty,L"standard console input has no TTY vendor device path"))return false;
	efi_handle*handles=NULL;
	uintn_t count=0;
	if(!serial_status(serial_probe.boot->locate_handle_buffer(search_by_protocol,&serial_guid,NULL,&count,&handles),EFI_SUCCESS))return false;
	bool selected=false;
	for(uintn_t i=0;i<count&&!selected;i++){
		efi_serial_io_protocol*serial=NULL;
		efi_simple_text_input_protocol*input=NULL;
		efi_simple_text_output_protocol*output=NULL;
		efi_device_path_protocol*path=NULL;
		if(serial_probe.boot->handle_proto(handles[i],&input_guid,(void**)&input)!=EFI_SUCCESS||
			serial_probe.boot->handle_proto(handles[i],&output_guid,(void**)&output)!=EFI_SUCCESS||
			serial_probe.boot->handle_proto(handles[i],&path_guid,(void**)&path)!=EFI_SUCCESS)continue;
		serial_console_path*tty=(void*)path;
		bool actual_tty=tty&&tty->header.type==HARDWARE_DEVICE_PATH&&tty->header.sub_type==HW_VENDOR_DP&&
			tty->header.length>=sizeof(*tty)&&guid_equal((uint8_t*)tty+offsetof(serial_console_path,guid),&tty_path_guid)&&tty->source==SERIAL_PATH_TTY&&
			tty->endpoint==standard->endpoint&&tty->backend==standard->backend;
		if(!actual_tty)continue;
		const uart_device_path*uart=(void*)((uint8_t*)tty+sizeof(*tty));
		bool uart_path=uart->header.type==MESSAGING_DEVICE_PATH&&uart->header.sub_type==MSG_UART_DP&&
			uart->header.length==sizeof(*uart)&&!uart->reserved;
		if(!serial_valid(uart_path,L"physical SerialIo handle is missing a standard UART messaging node"))break;
		if(!serial_status(serial_probe.boot->handle_proto(handles[i],&serial_guid,(void**)&serial),EFI_SUCCESS))break;
		bool methods=serial&&serial->revision>=EFI_SERIAL_IO_PROTOCOL_REVISION1&&serial->reset&&serial->set_attrs&&
			serial->set_control&&serial->get_control&&serial->write&&serial->read&&serial->mode&&input&&output;
		if(!serial_valid(methods,L"selected SerialIo methods, mode or paired console protocols are missing"))break;
		bool uart_mode=uart->baud_rate==serial->mode->baud_rate&&uart->data_bits==serial->mode->data_bits&&
			uart->parity==serial->mode->parity&&uart->stop_bits==serial->mode->stop_bits;
		if(!serial_valid(uart_mode,L"UART device path differs from the actual published serial attributes"))break;
		serial_probe.serial=serial;
		serial_probe.input=input;
		serial_probe.output=output;
		serial_probe.mode=serial->mode;
		selected=true;
	}
	if(!serial_status(serial_probe.boot->free_pool(handles),EFI_SUCCESS))return false;
	return serial_valid(selected,L"real console TTY SerialIo could not be found");
}

bool serial_safe_attributes(uint32_t timeout){
	efi_serial_io_protocol*serial=serial_probe.serial;
	efi_status status=serial->set_attrs(
		serial,serial_probe.saved_mode.baud_rate,serial_probe.saved_mode.receive_fifo_depth,timeout,parity_no,8,stop_bits_one
	);
	if(!serial_status(status,EFI_SUCCESS))return false;
	uint64_t requested=serial_probe.saved_mode.baud_rate,actual=serial_probe.mode->baud_rate;
	uint64_t difference=actual>requested?actual-requested:requested-actual;
	bool baud=requested?difference<=requested/100+1:actual==0;
	bool correct=serial_probe.mode->timeout==timeout&&serial_probe.mode->data_bits==8&&
		serial_probe.mode->parity==parity_no&&serial_probe.mode->stop_bits==stop_bits_one&&baud&&
		serial_probe.mode->receive_fifo_depth==serial_probe.saved_mode.receive_fifo_depth;
	return serial_valid(correct,L"safe SetAttributes changed baud/FIFO or did not retain timeout and 8N1 scalar arguments");
}

static bool validation(void){
	serial_probe.phase=L"SerialIo validates This and raw read/write/control pointers";
	efi_serial_io_protocol*serial=serial_probe.serial;
	uint8_t byte=0;
	uintn_t size=1;
	uint32_t control=0;
	if(!serial_status(serial->get_control(NULL,&control),EFI_INVALID_PARAMETER)||
		!serial_status(serial->get_control((void*)serial_probe.input,&control),EFI_INVALID_PARAMETER)||
		!serial_status(serial->get_control(serial,NULL),EFI_INVALID_PARAMETER)||
		!serial_status(serial->get_control(serial,(void*)1),EFI_INVALID_PARAMETER)||
		!serial_status(serial->read(serial,NULL,&byte),EFI_INVALID_PARAMETER)||
		!serial_status(serial->read(serial,(void*)1,&byte),EFI_INVALID_PARAMETER)||
		!serial_status(serial->write(serial,NULL,&byte),EFI_INVALID_PARAMETER)||
		!serial_status(serial->write(serial,(void*)1,&byte),EFI_INVALID_PARAMETER))return false;
	size=1;
	if(!serial_status(serial->read(serial,&size,NULL),EFI_INVALID_PARAMETER))return false;
	size=1;
	if(!serial_status(serial->read(serial,&size,(void*)1),EFI_INVALID_PARAMETER))return false;
	size=1;
	if(!serial_status(serial->write(serial,&size,NULL),EFI_INVALID_PARAMETER))return false;
	size=1;
	if(!serial_status(serial->write(serial,&size,(void*)1),EFI_INVALID_PARAMETER))return false;
	if(!serial_status(serial->set_control(serial,UINT32_C(0x80000000)),EFI_UNSUPPORTED))return false;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid((control&EFI_SERIAL_CONTROL_WRITABLE)==serial_probe.safe_control,L"rejected control flags changed writable UART controls"))return false;
	size=0;
	if(!serial_status(serial->read(serial,&size,&byte),EFI_SUCCESS)||!serial_valid(!size,L"zero-length Read returned bytes"))return false;
	if(!serial_status(serial->write(serial,&size,&byte),EFI_SUCCESS)||!serial_valid(!size,L"zero-length Write returned bytes"))return false;
	return true;
}

static bool attributes(void){
	serial_probe.phase=L"all seven SetAttributes scalars and invalid stop-bits x6 are checked";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US))return false;
	uint64_t baud=serial_probe.saved_mode.baud_rate;
	uint32_t fifo=serial_probe.saved_mode.receive_fifo_depth,timeout=EFI_SERIAL_SHORT_TIMEOUT_US;
	if(!serial_status(serial->set_attrs(serial,baud,fifo,timeout,parity_no,8,(efi_stop_bits_type)UINT32_MAX),EFI_INVALID_PARAMETER)||
		!serial_status(serial->set_attrs(serial,baud,fifo,timeout,(efi_parity_type)UINT32_MAX,8,stop_bits_one),EFI_INVALID_PARAMETER)||
		!serial_status(serial->set_attrs(serial,baud,fifo,timeout,parity_no,1,stop_bits_one),EFI_INVALID_PARAMETER)||
		!serial_status(serial->set_attrs(serial,baud,fifo,timeout,parity_no,8,stop_bits_one_five),EFI_INVALID_PARAMETER)||
		!serial_status(serial->set_attrs(serial,baud,UINT32_MAX,timeout,parity_no,8,stop_bits_one),EFI_INVALID_PARAMETER)||
		!serial_status(serial->set_attrs(serial,UINT64_MAX,fifo,timeout,parity_no,8,stop_bits_one),EFI_INVALID_PARAMETER))return false;
	bool unchanged=serial_probe.mode->data_bits==8&&serial_probe.mode->parity==parity_no&&
		serial_probe.mode->stop_bits==stop_bits_one&&serial_probe.mode->timeout==timeout;
	if(!serial_valid(unchanged,L"rejected SetAttributes changed serial state"))return false;
	serial_probe.phase=L"SetAttributes zero values select real device defaults";
	if(!serial_status(serial->set_attrs(serial,0,0,0,parity_default,0,stop_bits_default),EFI_SUCCESS))return false;
	bool defaults=serial_probe.mode->data_bits==8&&serial_probe.mode->parity==parity_no&&serial_probe.mode->stop_bits==stop_bits_one&&
		serial_probe.mode->receive_fifo_depth&&serial_probe.mode->timeout;
	if(!serial_valid(defaults,L"zero SetAttributes left default sentinels instead of the console's real 8N1 defaults"))return false;
	return serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US);
}

static bool hardware_controls(void){
	serial_probe.phase=L"hardware loopback control changes are reported and restored without physical writes";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_status(serial->set_control(serial,serial_probe.safe_control),EFI_SUCCESS))return false;
	uint32_t control=0;
	if(serial_probe.mode->control_mask&EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE){
		uint32_t loopback=serial_probe.safe_control|EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE;
		if(!serial_status(serial->set_control(serial,loopback),EFI_SUCCESS)||!serial_status(serial->get_control(serial,&control),EFI_SUCCESS))return false;
		if(!serial_valid(control&EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE,L"hardware loopback did not appear in GetControl"))return false;
		if(!serial_status(serial->set_control(serial,serial_probe.safe_control),EFI_SUCCESS)||!serial_status(serial->get_control(serial,&control),EFI_SUCCESS))
			return false;
		if(!serial_valid(!(control&EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE),L"hardware loopback remained enabled"))return false;
	}else if(!serial_status(serial->set_control(serial,serial_probe.safe_control|EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE),EFI_UNSUPPORTED))return false;
	return true;
}

static bool restore(void){
	if(!serial_probe.saved)return true;
	efi_serial_io_protocol*serial=serial_probe.serial;
	serial->mode=serial_probe.mode;
	efi_status control=serial->set_control(serial,serial_probe.safe_control);
	efi_status reset=serial->reset(serial);
	efi_serial_io_mode*saved=&serial_probe.saved_mode;
	efi_status attributes=serial->set_attrs(
		serial,saved->baud_rate,saved->receive_fifo_depth,saved->timeout,(efi_parity_type)saved->parity,
		(uint8_t)saved->data_bits,(efi_stop_bits_type)saved->stop_bits
	);
	efi_status original=serial->set_control(serial,serial_probe.saved_control);
	if(control!=EFI_SUCCESS||reset!=EFI_SUCCESS||attributes!=EFI_SUCCESS||original!=EFI_SUCCESS){
		serial_probe.actual=control!=EFI_SUCCESS?control:reset!=EFI_SUCCESS?reset:attributes!=EFI_SUCCESS?attributes:original;
		serial_probe.expected=EFI_SUCCESS;
		serial_probe.failure=L"restoring the console UART attributes/control failed";
		return false;
	}
	uint32_t current=0;
	if(!serial_status(serial->get_control(serial,&current),EFI_SUCCESS))return false;
	uint64_t baud=serial_probe.mode->baud_rate,difference=baud>saved->baud_rate?baud-saved->baud_rate:saved->baud_rate-baud;
	bool restored_baud=saved->baud_rate?difference<=saved->baud_rate/100+1:baud==0;
	bool restored=restored_baud&&serial_probe.mode->receive_fifo_depth==saved->receive_fifo_depth&&
		serial_probe.mode->timeout==saved->timeout&&serial_probe.mode->data_bits==saved->data_bits&&
		serial_probe.mode->parity==saved->parity&&serial_probe.mode->stop_bits==saved->stop_bits&&
		(current&EFI_SERIAL_CONTROL_WRITABLE)==serial_probe.saved_control;
	if(!serial_valid(restored,L"UART readback did not retain the restored original attributes/control"))return false;
	serial_probe.saved=false;
	return true;
}

static void output_hex(uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)serial_probe.system->con_stdout->output_string(serial_probe.system->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	serial_probe.system=system;
	serial_probe.boot=system->boot_services;
	if(!select_console())goto failed;
	uint32_t control=0;
	if(!serial_status(serial_probe.serial->get_control(serial_probe.serial,&control),EFI_SUCCESS))goto failed;
	serial_probe.saved_mode=*serial_probe.mode;
	serial_probe.saved_control=control&EFI_SERIAL_CONTROL_WRITABLE;
	serial_probe.safe_control=serial_probe.saved_control&~(EFI_SERIAL_CONTROL_LOOPBACK|EFI_SERIAL_HARDWARE_FLOW_CONTROL_ENABLE);
	bool original_safe=serial_probe.saved_mode.data_bits==8&&serial_probe.saved_mode.parity==parity_no&&
		serial_probe.saved_mode.stop_bits==stop_bits_one&&!(serial_probe.saved_control&EFI_SERIAL_CONTROL_LOOPBACK);
	if(!serial_valid(original_safe,L"console UART initial settings are not safe 8N1 with loopback disabled"))goto failed;
	serial_probe.saved=true;
	if(!serial_status(serial_probe.serial->reset(serial_probe.serial),EFI_SUCCESS)||
		!serial_status(serial_probe.serial->set_control(serial_probe.serial,serial_probe.safe_control),EFI_SUCCESS)||!validation()||!attributes()||
		!hardware_controls()||!serial_transfer_tests()||!serial_public_state_test())goto failed;
	if(!restore())goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI serial service probe passed\r\n");
failed:
	(void)restore();
	if(serial_probe.loop_pool){
		(void)serial_probe.boot->free_pool(serial_probe.loop_pool);
		serial_probe.loop_pool=NULL;
	}
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI serial probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)serial_probe.phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)serial_probe.failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(serial_probe.actual);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(serial_probe.expected);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return EFI_COMPROMISED_DATA;
}
