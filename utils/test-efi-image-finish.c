/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<assert.h>
#include<setjmp.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include"../kernel/uefi/execution/image-return.h"

typedef uint64_t uintn_t;
typedef intptr_t intn_t;
#include"../kernel/uefi/execution/service-id.h"
#define EFI_IMAGE_LOADED 0
#define EFI_IMAGE_RUNNING 1
#define EFI_IMAGE_DEAD 4
#define EFI_IMAGE_CALL_START 0
#define SUBSYS_EFI_APP 10
#define log_info(...) ((void)0)
typedef struct cpu_context_aarch64{
	uint64_t gregs[4];
}cpu_context_aarch64;
typedef struct cpu_context{cpu_context_aarch64 arm64;}cpu_context;
typedef struct task{
	uint64_t image_status;
	bool image_status_valid;
	unsigned char image_exit_data[256];
	uint16_t image_exit_data_size;
}task;
typedef struct efi_image_record{
	unsigned state,subsystem;
	uint64_t metadata;
}efi_image_record;
typedef struct efi_image_call{efi_image_record*target;unsigned type;}efi_image_call;
typedef struct efi_domain{int lock;}efi_domain;
typedef struct efi_execution{
	efi_domain*domain;
	efi_image_record*root,*current;
	unsigned call_depth;
	efi_image_call calls[1];
	bool returned;
	uint64_t handle_key;
}efi_execution;
static efi_image_record record={.state=EFI_IMAGE_RUNNING,.subsystem=SUBSYS_EFI_APP,.metadata=0x12345678};
static uint16_t payload[]={'E','x','i','t',0};
static uint16_t large_payload[140];
static unsigned snapshots,nested_returns;
static uint64_t nested_status;
static jmp_buf exited;
static int exit_code;
static void mutex_lock_uninterruptible(int*lock){(void)lock;}
static void mutex_unlock(int*lock){(void)lock;}
static efi_image_record*efi_image_find_get(efi_domain*domain,uint64_t handle){
	(void)domain;return handle==record.metadata?&record:NULL;
}
static void efi_image_state_set(efi_image_record*image,unsigned state){image->state=state;}
static void efi_image_detach(efi_image_record*image){image->state=EFI_IMAGE_DEAD;}
static void efi_image_unref(efi_image_record*image){(void)image;}
static efi_status exit_snapshot(efi_execution*image,uint64_t address,size_t size,void**output){
	(void)image;
	assert((address==(uintptr_t)payload&&size==sizeof(payload))||
		(address==(uintptr_t)large_payload&&size==sizeof(large_payload)));
	snapshots++;
	*output=malloc(size);
	assert(*output);
	memcpy(*output,(void*)(uintptr_t)address,size);
	return EFI_SUCCESS;
}
static efi_status finish_call(efi_execution*image,task*owner,cpu_context*context,efi_status status,const void*data,size_t size){
	(void)image;(void)owner;(void)context;
	assert(size==sizeof(payload)&&!memcmp(data,payload,size));
	nested_returns++;
	nested_status=status;
	return EFI_SUCCESS;
}
static void finish_record(efi_image_record*image,efi_status status,bool unload){
	(void)status;(void)unload;efi_image_detach(image);
}
static bool efi_image_connections_begin(efi_execution*image,task*owner,cpu_context*context,uint64_t key,efi_status status,bool root){
	(void)image;(void)owner;(void)context;(void)key;(void)status;(void)root;return false;
}
_Noreturn static void task_exit(int code){exit_code=code;longjmp(exited,1);}
#include EFI_FINISH_IMAGE_SOURCE

static void root_exit(uint64_t status,size_t size,uint64_t address){
	static efi_domain domain;
	static efi_execution image;
	static task owner;
	static cpu_context context;
	image=(efi_execution){.domain=&domain,.root=&record,.current=&record};
	memset(&owner,0,sizeof(owner));
	context=(cpu_context){.arm64.gregs={record.metadata,status,size,address}};
	bool transitioned=false;
	record.state=EFI_IMAGE_RUNNING;
	snapshots=0;
	if(!setjmp(exited)){
		(void)finish_image(&image,&owner,&context,EFI_SVC_EXIT,&transitioned);
		assert(!"a valid root Exit must terminate execution");
	}
	assert(owner.image_status_valid&&owner.image_status==status);
	assert(exit_code==((status&MAX_BIT)?1:0));
	bool supplied=size&&address;
	assert(snapshots==(unsigned)supplied);
	size_t expected=size>sizeof(owner.image_exit_data)?sizeof(owner.image_exit_data):size;
	assert(owner.image_exit_data_size==(supplied?expected:0));
	if(supplied){
		size_t prefix=size>expected?expected-sizeof(uint16_t):expected;
		assert(!memcmp(owner.image_exit_data,(void*)(uintptr_t)address,prefix));
		if(size>expected){
			uint16_t end;
			memcpy(&end,owner.image_exit_data+expected-sizeof(end),sizeof(end));
			assert(!end);
		}
	}
}

int main(void){
	root_exit(MAX_BIT|21,sizeof(payload),(uintptr_t)payload);
	root_exit(0,sizeof(payload),(uintptr_t)payload);
	root_exit(0,0,(uintptr_t)payload);
	root_exit(MAX_BIT|21,sizeof(payload),0);
	efi_domain domain={0};
	efi_execution image={.domain=&domain,.root=&record,.current=&record};
	task owner={0};
	cpu_context context={.arm64.gregs={record.metadata+1,MAX_BIT|21,sizeof(payload),(uintptr_t)payload}};
	bool transitioned=false;
	snapshots=0;
	assert(finish_image(&image,&owner,&context,EFI_SVC_EXIT,&transitioned)==EFI_INVALID_PARAMETER);
	assert(!snapshots&&!owner.image_status_valid);
	context.arm64.gregs[0]=record.metadata;
	record.state=EFI_IMAGE_LOADED;
	assert(finish_image(&image,&owner,&context,EFI_SVC_EXIT,&transitioned)==EFI_SUCCESS);
	assert(!snapshots&&record.state==EFI_IMAGE_DEAD);
	record.state=EFI_IMAGE_RUNNING;
	image.call_depth=1;
	image.calls[0]=(efi_image_call){.target=&record,.type=EFI_IMAGE_CALL_START};
	assert(finish_image(&image,&owner,&context,EFI_SVC_EXIT,&transitioned)==EFI_SUCCESS);
	assert(transitioned&&nested_returns==1&&nested_status==(MAX_BIT|21));
	assert(!owner.image_status_valid&&!owner.image_exit_data_size);
	for(size_t i=0;i<139;i++)large_payload[i]='z';
	root_exit(0,sizeof(large_payload),(uintptr_t)large_payload);
	root_exit(MAX_BIT|21,sizeof(large_payload),(uintptr_t)large_payload);
	puts("PASS: production finish_image decoding, CoreExit and UCS-2 truncation, 9 cases");
	return 0;
}
