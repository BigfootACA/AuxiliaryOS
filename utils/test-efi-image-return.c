/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<assert.h>
#include<stdio.h>
#include"../kernel/uefi/execution/image-return.h"

int main(void){
	const uint64_t handle=UINT64_C(0x123456789abcdef0);
	const uint64_t aborted=UINT64_C(0x8000000000000015);
	const uint64_t address=UINT64_C(0xfedcba9876543000);
	uint64_t registers[]={handle,aborted,28,address};
	efi_image_return result=efi_image_return_decode(registers,true);
	assert(result.handle==handle);
	assert(result.status==aborted);
	assert(result.size==28);
	assert(result.data==address);
	registers[1]=0;
	result=efi_image_return_decode(registers,true);
	assert(result.status==0);
	assert(result.size==28&&result.data==address);
	registers[3]=0;
	result=efi_image_return_decode(registers,true);
	assert(result.handle==handle&&result.size==28&&result.data==0);
	registers[0]=aborted;
	result=efi_image_return_decode(registers,false);
	assert(result.status==aborted);
	assert(result.handle==0&&result.size==0&&result.data==0);
	registers[0]=0;
	result=efi_image_return_decode(registers,false);
	assert(result.status==0);
	assert(result.handle==0&&result.size==0&&result.data==0);
	puts("PASS: EFI Exit/return register decoding, 5 cases");
	return 0;
}
