/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"serial-contract.h"

static bool leap(unsigned year){
	return !(year%4)&&(year%100||!(year%400));
}

bool serial_timestamp(uint64_t*microseconds){
	efi_time time={0};
	efi_status status=serial_probe.system->runtime_services->get_time(&time,NULL);
	if(!serial_status(status,EFI_SUCCESS))return false;
	bool valid_time=time.year>=1900&&time.year<=9999&&time.month>=1&&time.month<=12&&time.day>=1&&time.day<=31&&
		time.hour<24&&time.minute<60&&time.second<60&&time.nanosecond<1000000000;
	if(!serial_valid(valid_time,L"GetTime returned an invalid timeout measurement clock"))return false;
	static const unsigned months[]={31,28,31,30,31,30,31,31,30,31,30,31};
	uint64_t days=0;
	for(unsigned year=1900;year<time.year;year++)days+=leap(year)?366:365;
	for(unsigned month=1;month<time.month;month++)days+=months[month-1]+(month==2&&leap(time.year));
	days+=time.day-1;
	uint64_t seconds=((days*24+time.hour)*60+time.minute)*60+time.second;
	*microseconds=seconds*1000000+time.nanosecond/1000;
	return true;
}

bool serial_elapsed(uint64_t before,uint32_t timeout){
	uint64_t after=0;
	if(!serial_timestamp(&after))return false;
	bool bounded=after>=before&&after-before>=timeout/2&&after-before<=(uint64_t)timeout*100+100000;
	return serial_valid(bounded,L"serial timeout returned immediately or exceeded its bounded private timeout");
}

bool serial_wait_input(bool available){
	uint64_t before=0;
	if(!serial_timestamp(&before))return false;
	for(;;){
		uint32_t control=0;
		if(!serial_status(serial_probe.serial->get_control(serial_probe.serial,&control),EFI_SUCCESS))return false;
		bool present=!(control&EFI_SERIAL_INPUT_BUFFER_EMPTY);
		if(present==available)return true;
		uint64_t now=0;
		if(!serial_timestamp(&now))return false;
		if(now<before||now-before>=5000000)return serial_valid(false,L"GetControl did not reflect the injected raw RX state");
		if(!serial_status(serial_probe.boot->stall(1000),EFI_SUCCESS))return false;
	}
}

static bool empty_read(void){
	efi_serial_io_protocol*serial=serial_probe.serial;
	uint8_t byte=0;
	uintn_t size=1;
	uint64_t before=0;
	if(!serial_timestamp(&before))return false;
	if(!serial_status(serial->read(serial,&size,&byte),EFI_TIMEOUT)||!serial_valid(!size,L"empty serial Read returned bytes"))return false;
	return serial_elapsed(before,EFI_SERIAL_SHORT_TIMEOUT_US);
}

static bool software_write_partial(void){
	serial_probe.phase=L"software-loopback full FIFO Write times out with an exact partial count";
	efi_serial_io_protocol*serial=serial_probe.serial;
	uintn_t capacity=EFI_SERIAL_FIXTURE_LOOP_CAPACITY;
	if(!serial_status(serial_probe.boot->alloc_pool(efi_bs_data,capacity*2+1,&serial_probe.loop_pool),EFI_SUCCESS))return false;
	uint8_t*payload=serial_probe.loop_pool,*readback=payload+capacity+1;
	for(uintn_t i=0;i<capacity+1;i++)payload[i]=(uint8_t)(i*29+0x31);
	uint64_t before=0;
	if(!serial_timestamp(&before))return false;
	uintn_t size=capacity+1;
	if(!serial_status(serial->write(serial,&size,payload),EFI_TIMEOUT)||
		!serial_valid(size==capacity,L"full software-loopback Write count differs from its defined FIFO capacity")||
		!serial_elapsed(before,EFI_SERIAL_SHORT_TIMEOUT_US))return false;
	uint32_t control=0;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid(!(control&EFI_SERIAL_INPUT_BUFFER_EMPTY),L"full loopback FIFO was reported empty"))return false;
	size=capacity;
	if(!serial_status(serial->read(serial,&size,readback),EFI_SUCCESS)||!serial_valid(size==capacity,L"full loopback FIFO Read count differs"))return false;
	for(uintn_t i=0;i<capacity;i++)if(!serial_valid(readback[i]==payload[i],L"loopback FIFO wrap reordered or lost bytes"))return false;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid(control&EFI_SERIAL_INPUT_BUFFER_EMPTY,L"full loopback FIFO did not drain completely"))return false;
	if(!serial_status(serial_probe.boot->free_pool(serial_probe.loop_pool),EFI_SUCCESS))return false;
	serial_probe.loop_pool=NULL;
	return true;
}

static bool software_loopback(void){
	serial_probe.phase=L"private software-loopback FIFO does not write the physical UART";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_valid(serial_probe.mode->control_mask&EFI_SERIAL_INPUT_BUFFER_EMPTY,L"SerialIo lacks mandatory INPUT_BUFFER_EMPTY"))return false;
	if(!serial_valid(serial_probe.mode->control_mask&EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE,L"SerialIo software-loopback capability is missing"))return false;
	if(!serial_status(serial->reset(serial),EFI_SUCCESS)||!serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US)||
		!serial_status(serial->set_control(serial,serial_probe.safe_control|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE),EFI_SUCCESS))return false;
	uint32_t control=0;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid((control&EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE)&&(control&EFI_SERIAL_INPUT_BUFFER_EMPTY),L"new software loopback is not empty"))
		return false;
	uint8_t payload[]={0x00,0x0D,0x0A,0xC3,0xA9,L'A',L'B',L'C'};
	uintn_t size=sizeof(payload);
	if(!serial_status(serial->write(serial,&size,payload),EFI_SUCCESS)||!serial_valid(size==sizeof(payload),L"software-loopback Write count differs"))
		return false;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid(!(control&EFI_SERIAL_INPUT_BUFFER_EMPTY),L"software loopback did not report pending RX"))return false;
	uint8_t buffer[sizeof(payload)]={0};
	size=3;
	if(!serial_status(serial->read(serial,&size,buffer),EFI_SUCCESS)||!serial_valid(size==3,L"software-loopback partial Read count differs"))return false;
	for(uintn_t i=0;i<size;i++)if(!serial_valid(buffer[i]==payload[i],L"software-loopback FIFO reordered binary bytes"))return false;
	size=sizeof(buffer);
	uint64_t before=0;
	if(!serial_timestamp(&before))return false;
	if(!serial_status(serial->read(serial,&size,buffer),EFI_TIMEOUT)||!serial_valid(size==sizeof(payload)-3,L"timed loopback Read lost its partial count"))
		return false;
	for(uintn_t i=0;i<size;i++)if(!serial_valid(buffer[i]==payload[i+3],L"timed loopback Read lost binary tail bytes"))return false;
	if(!serial_elapsed(before,EFI_SERIAL_SHORT_TIMEOUT_US)||!serial_status(serial->get_control(serial,&control),EFI_SUCCESS))return false;
	if(!serial_valid(control&EFI_SERIAL_INPUT_BUFFER_EMPTY,L"drained software-loopback FIFO is still nonempty")||!empty_read())return false;
	if(serial_probe.mode->control_mask&EFI_SERIAL_OUTPUT_BUFFER_EMPTY){
		if(!serial_valid(control&EFI_SERIAL_OUTPUT_BUFFER_EMPTY,L"software loopback left the advertised output buffer nonempty"))return false;
	}
	if(!software_write_partial())return false;
	return serial_status(serial->set_control(serial,serial_probe.safe_control),EFI_SUCCESS);
}

static bool physical_raw_input(void){
	serial_probe.phase=L"host serial NUL/CR/LF/UTF8 bytes are read raw without key decoding";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_status(serial->reset(serial),EFI_SUCCESS)||!serial_status(serial->set_control(serial,serial_probe.safe_control),EFI_SUCCESS)||
		!serial_safe_attributes(EFI_SERIAL_HOST_TIMEOUT_US))return false;
	if(!serial_status(serial_probe.system->con_stdout->output_string(serial_probe.system->con_stdout,L"EFI serial input ready\r\n"),EFI_SUCCESS))
		return false;
	if(!serial_wait_input(true))return false;
	uint8_t expected[]={0x00,0x0D,0x0A,0xC3,0xA9},buffer[sizeof(expected)]={0};
	uintn_t size=sizeof(buffer);
	if(!serial_status(serial->read(serial,&size,buffer),EFI_SUCCESS)||!serial_valid(size==sizeof(expected),L"raw serial Read count differs"))return false;
	for(uintn_t i=0;i<size;i++)if(!serial_valid(buffer[i]==expected[i],L"serial byte stream translated NUL, CR/LF or UTF8"))return false;
	return serial_wait_input(false);
}

static bool physical_raw_output(void){
	serial_probe.phase=L"physical SerialIo Write preserves CR/LF without text newline translation";
	static const uint8_t payload[]="EFI serial raw output\r\n";
	uintn_t size=sizeof(payload)-1;
	efi_serial_io_protocol*serial=serial_probe.serial;
	return serial_status(serial->write(serial,&size,(void*)payload),EFI_SUCCESS)&&
		serial_valid(size==sizeof(payload)-1,L"physical serial Write returned the wrong actual byte count");
}

static bool physical_partial_input(void){
	serial_probe.phase=L"raw serial timeout retains the actual host byte count";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US))return false;
	if(!serial_status(serial_probe.system->con_stdout->output_string(serial_probe.system->con_stdout,L"EFI serial partial ready\r\n"),EFI_SUCCESS))
		return false;
	if(!serial_wait_input(true))return false;
	uint8_t buffer[4]={0};
	uintn_t size=sizeof(buffer);
	uint64_t before=0;
	if(!serial_timestamp(&before))return false;
	if(!serial_status(serial->read(serial,&size,buffer),EFI_TIMEOUT)||
		!serial_valid(size==2&&buffer[0]==L'x'&&buffer[1]==L'y',L"timed physical Read did not return the two injected bytes"))return false;
	return serial_elapsed(before,EFI_SERIAL_SHORT_TIMEOUT_US)&&serial_wait_input(false);
}

static bool physical_reset(void){
	serial_probe.phase=L"Serial Reset discards only this interface's pending raw RX";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_status(serial_probe.system->con_stdout->output_string(serial_probe.system->con_stdout,L"EFI serial reset ready\r\n"),EFI_SUCCESS))
		return false;
	if(!serial_wait_input(true)||!serial_status(serial->reset(serial),EFI_SUCCESS)||!serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US)||
		!serial_wait_input(false))return false;
	uint32_t control=0;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS)||
		!serial_valid(!(control&EFI_SERIAL_CONTROL_WRITABLE),L"Reset did not restore the default serial controls"))return false;
	return empty_read();
}

bool serial_public_state_test(void){
	serial_probe.phase=L"writable SerialIo Mode pointer/data cannot replace private timeout and UART state";
	efi_serial_io_protocol*serial=serial_probe.serial;
	if(!serial_safe_attributes(EFI_SERIAL_SHORT_TIMEOUT_US)||!serial_wait_input(false))return false;
	serial_probe.mode->timeout=UINT32_MAX;
	serial_probe.mode->data_bits=1;
	serial_probe.mode->parity=UINT32_MAX;
	serial_probe.mode->stop_bits=UINT32_MAX;
	serial_probe.mode->control_mask=UINT32_MAX;
	serial->mode=(void*)1;
	uint64_t before=0;
	bool timed=serial_timestamp(&before);
	uint8_t byte=0;
	uintn_t size=1;
	efi_status status=EFI_DEVICE_ERROR;
	if(timed)status=serial->read(serial,&size,&byte);
	serial->mode=serial_probe.mode;
	if(!timed||!serial_status(status,EFI_TIMEOUT)||!serial_valid(!size,L"patched public serial Mode changed raw input behavior"))return false;
	if(!serial_elapsed(before,EFI_SERIAL_SHORT_TIMEOUT_US))return false;
	uint32_t control=0;
	if(!serial_status(serial->get_control(serial,&control),EFI_SUCCESS))return false;
	bool private_state=serial_probe.mode->timeout==EFI_SERIAL_SHORT_TIMEOUT_US&&serial_probe.mode->data_bits==8&&
		serial_probe.mode->parity==parity_no&&serial_probe.mode->stop_bits==stop_bits_one&&serial_probe.mode->control_mask!=UINT32_MAX;
	return serial_valid(private_state,L"SerialIo trusted patched mode attributes or capability bits");
}

bool serial_transfer_tests(void){
	return software_loopback()&&physical_raw_input()&&physical_raw_output()&&physical_partial_input()&&physical_reset();
}
