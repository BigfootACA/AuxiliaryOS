// SPDX-License-Identifier: LGPL-3.0-or-later
#include<efi/efi_spec.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/simple_filesystem.h>

static const efi_guid block_guid=EFI_BLOCK_IO_PROTOCOL_GUID;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid image_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid fs_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static const efi_guid partition={0xc79659c6,0x1fcf,0x4db1,{0xab,0x59,0x0d,0xb4,0xdb,0x62,0xf3,0x08}};
static uint8_t sector[512] __attribute__((aligned(4096)));
static const uint64_t cycle_seed=UINT64_C(0x4b00000000000000);
static const uint64_t cycle_enable=UINT64_C(1)<<31;

void*memcpy(void*out,const void*in,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=((const uint8_t*)in)[i];
	return out;
}
void*memset(void*out,int value,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=(uint8_t)value;
	return out;
}

static bool same(const void*left,const void*right,size_t length){
	for(size_t i=0;i<length;i++)if(((const uint8_t*)left)[i]!=((const uint8_t*)right)[i])return false;
	return true;
}

static bool gpt_path(const efi_device_path_protocol*node,uint64_t blocks){
	for(unsigned i=0;i<8&&node->length>=sizeof(*node)&&node->length<=128;i++){
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_HARDDRIVE_DP){
			harddrive_device_path hd;
			if(node->length!=sizeof(hd))return false;
			memcpy(&hd,node,sizeof(hd));
			const efi_device_path_protocol*end=(const void*)((const uint8_t*)node+node->length);
			return hd.part_number==1&&hd.part_start==2048&&hd.part_size==blocks&&
				hd.mbr_type==MBR_TYPE_EFI_PARTITION_TABLE_HEADER&&hd.signature_type==SIGNATURE_TYPE_GUID&&
				same(hd.signature,&partition,sizeof(partition))&&end->type==DEVICE_PATH_TYPE_END&&end->sub_type==DEVICE_PATH_SUB_TYPE_END;
		}
		if(node->type==DEVICE_PATH_TYPE_END)return false;
		node=(const void*)((const uint8_t*)node+node->length);
	}
	return false;
}

static bool proof_file(efi_simple_file_system_protocol*fs){
	efi_file_protocol*root=NULL,*file=NULL;
	char data[64];
	uintn_t size=sizeof(data);
	static const char expected[]="EFI VM selected boot disk\n";
	if(fs->open_volume(fs,&root)!=EFI_SUCCESS)return false;
	bool passed=root->open(root,&file,L"\\proof.txt",EFI_FILE_MODE_READ,0)==EFI_SUCCESS;
	if(passed){
		passed=file->read(file,&size,data)==EFI_SUCCESS&&size==sizeof(expected)-1&&same(data,expected,size);
		passed=file->close(file)==EFI_SUCCESS&&passed;
	}
	passed=root->open(root,&file,L"\\proof.txt",EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE,0)==EFI_WRITE_PROTECTED&&passed;
	return root->close(root)==EFI_SUCCESS&&passed;
}

static efi_status leave_boot_services(efi_boot_services*boot,efi_handle image){
	uint8_t map[8192] __attribute__((aligned(8)));
	efi_status status=EFI_INVALID_PARAMETER;
	for(unsigned i=0;i<8&&status==EFI_INVALID_PARAMETER;i++){
		uintn_t size=sizeof(map),key,stride;
		uint32_t version;
		status=boot->get_mem_map(&size,(void*)map,&key,&stride,&version);
		if(status!=EFI_SUCCESS)return status;
		status=boot->exit_boot_services(image,key);
	}
	return status;
}

static uint64_t cycle_count(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,pmccntr_el0":"=r"(value)::"memory");
	return value;
}

static bool check_cycle_counter(void){
	uint64_t first=cycle_count(),next=first;
	for(unsigned attempt=0;attempt<16&&next==first;attempt++)next=cycle_count();
	__asm__ volatile("msr pmcntenclr_el0,%0; isb"::"r"(cycle_enable):"memory");
	uint64_t stopped=cycle_count();
	return first>=cycle_seed&&next>first&&stopped>=next&&cycle_count()==stopped;
}

extern char vm_media_vectors[];
extern char vm_media_debug_site[];
extern bool vm_media_debug_hit(uint64_t address,unsigned ec);
__asm__(
	".pushsection .text\n"
	".balign 2048\n"
	".global vm_media_vectors\n"
	"vm_media_vectors:\n"
	"b 1f\n"
	".space 0x1fc\n"
	"b 1f\n"
	".space 0x1fc\n"
	"b 1f\n"
	".space 0x3fc\n"
	"1: mrs x9, esr_el1\n"
	"cbnz w12, 3f\n"
	"mov w10, #0x1234\n"
	"movk w10, #0xf200, lsl #16\n"
	"cmp w9, w10\n"
	"b 4f\n"
	"3: lsr x9, x9, #26\n"
	"cmp w9, w12\n"
	"4:\n"
	"b.ne 2f\n"
	"mrs x9, elr_el1\n"
	"add x9, x9, #4\n"
	"msr elr_el1, x9\n"
	"mov x11, #1\n"
	"eret\n"
	"2: mov w0, #9\n"
	"movk w0, #0x8400, lsl #16\n"
	"hvc #0\n"
	"b 2b\n"
	".global vm_media_debug_hit, vm_media_debug_site\n"
	"vm_media_debug_hit:\n"
	"mov w11, #0\n"
	"mov w12, w1\n"
	"msr daifclr, #8\n"
	"isb\n"
	"vm_media_debug_site:\n"
	"ldr x10, [x0]\n"
	"msr daifset, #8\n"
	"mov w0, w11\n"
	"ret\n"
	".popsection\n"
);

static bool check_breakpoint(void){
	uint64_t vectors=(uintptr_t)vm_media_vectors,previous;
	register uint64_t handled __asm__("x11")=0;
	__asm__ volatile("mrs %0,vbar_el1; msr vbar_el1,%2; mov w12,#0; isb; brk #0x1234; msr vbar_el1,%0; isb"
		:"=&r"(previous),"+r"(handled):"r"(vectors):"x9","x10","x12","cc","memory");
	return handled==1;
}

#define GET_REG(_name,_value) do{__asm__ volatile("mrs %0," #_name:"=r"(_value));}while(0)
#define SET_REG(_name,_value) do{__asm__ volatile("msr " #_name ",%0; isb"::"r"((uint64_t)(_value)):"memory");}while(0)

static bool check_debug_bank(void){
	uint64_t id,old_vector,bvr,lock;
	GET_REG(id_aa64dfr0_el1,id);
	if((id&15)!=6||((id>>12)&15)<1||((id>>20)&15)<1||(id&0xf00))return false;
	GET_REG(vbar_el1,old_vector);
	SET_REG(vbar_el1,(uintptr_t)vm_media_vectors);
	SET_REG(dbgbvr0_el1,(uintptr_t)vm_media_debug_site);
	GET_REG(dbgbvr0_el1,bvr);
	SET_REG(dbgbcr0_el1,0x1e3);
	SET_REG(mdscr_el1,0xa000);
	uint64_t address=(uintptr_t)&cycle_seed;
	bool ok=bvr==(uintptr_t)vm_media_debug_site&&vm_media_debug_hit(address,0x31);
	SET_REG(oslar_el1,1);
	GET_REG(oslsr_el1,lock);
	ok=(lock&2)&&!vm_media_debug_hit(address,0x31)&&ok;
	SET_REG(oslar_el1,0);
	SET_REG(dbgbcr0_el1,0);
	SET_REG(dbgwvr0_el1,address);
	SET_REG(dbgwcr0_el1,0x1ffb);
	ok=vm_media_debug_hit(address,0x35)&&ok;
	SET_REG(dbgwcr0_el1,0);
	ok=!vm_media_debug_hit(address,0x35)&&ok;
	SET_REG(mdscr_el1,0);
	SET_REG(vbar_el1,old_vector);
	return ok;
}

#define CHECK(_test,_message) do{if(!(_test)){system->con_stdout->output_string(system->con_stdout,L"FAIL EFI VM media: " _message L"\r\n");return EFI_COMPROMISED_DATA;}}while(0)

efi_status efi_entry(efi_handle image,efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	CHECK(boot->locate_handle_buffer(search_by_protocol,&block_guid,NULL,&count,&handles)==EFI_SUCCESS,
		L"selected disk Block I/O is absent");
	CHECK(count==2,L"only the selected disk and its partition are visible");
	efi_loaded_image_protocol*loaded=NULL;
	CHECK(boot->handle_proto(image,&image_guid,(void**)&loaded)==EFI_SUCCESS&&loaded&&loaded->device_handle,
		L"loaded image has a backing partition");
	const char16 name[]=L"\\vm-media.efi";
	const efi_device_path_protocol*file=loaded->file_path;
	CHECK(file&&file->type==MEDIA_DEVICE_PATH&&file->sub_type==MEDIA_FILEPATH_DP&&
		file->length==sizeof(*file)+sizeof(name)&&same(file+1,name,sizeof(name)),L"loaded image carries its media-relative file path");
	unsigned roots=0,parts=0;
	efi_block_io_protocol*backing=NULL;
	uint32_t media_id=0;
	for(uintn_t i=0;i<count;i++){
		efi_block_io_protocol*block=NULL;
		CHECK(boot->handle_proto(handles[i],&block_guid,(void**)&block)==EFI_SUCCESS&&block&&block->media,
			L"each handle has Block I/O media");
		efi_block_io_media*media=block->media;
		CHECK(media->media_present&&media->read_only&&media->block_size==sizeof(sector),L"expose read-only 512-byte media");
		if(media->logical_partition){
			parts++;
			backing=block;
			media_id=media->media_id;
			efi_device_path_protocol*path=NULL;
			CHECK(loaded->device_handle==handles[i]&&boot->handle_proto(handles[i],&path_guid,(void**)&path)==EFI_SUCCESS&&
				path&&gpt_path(path,media->last_block+1),L"loaded image device path matches partition GPT identity and geometry");
			efi_simple_file_system_protocol*fs=NULL;
			CHECK(boot->handle_proto(handles[i],&fs_guid,(void**)&fs)==EFI_SUCCESS&&fs&&proof_file(fs),
				L"the same partition exposes real read-only filesystem data");
			CHECK(block->read_blocks(block,media->media_id,0,sizeof(sector),sector)==EFI_SUCCESS&&
				sector[510]==0x55&&sector[511]==0xaa,L"read the FAT boot sector through partition Block I/O");
		}else{
			roots++;
			CHECK(block->read_blocks(block,media->media_id,1,sizeof(sector),sector)==EFI_SUCCESS&&same(sector,"EFI PART",8),
				L"read the selected disk GPT through whole-disk Block I/O");
		}
		CHECK(block->write_blocks(block,media->media_id,0,sizeof(sector),sector)==EFI_WRITE_PROTECTED,L"reject media writes");
		CHECK(block->reset(block,false)==EFI_UNSUPPORTED,L"deny guest reset of the backing disk");
		CHECK(block->read_blocks(block,media->media_id,media->last_block+1,sizeof(sector),sector)==EFI_INVALID_PARAMETER,
			L"reject reads beyond the media");
	}
	(void)boot->free_pool(handles);
	CHECK(roots==1&&parts==1,L"see the matching whole disk and its one GPT partition");
	const uint64_t pmcr=UINT64_C(0x41);
	__asm__ volatile("msr pmccntr_el0,%0; msr pmcntenset_el0,%1; msr pmcr_el0,%2; isb"
		::"r"(cycle_seed),"r"(cycle_enable),"r"(pmcr):"memory");
	system->con_stdout->output_string(system->con_stdout,L"EFI VM media boot-service checks passed\r\n");
	CHECK(leave_boot_services(boot,image)==EFI_SUCCESS,L"ExitBootServices did not hand off");
	bool closed=backing->read_blocks(backing,media_id,0,sizeof(sector),sector)==EFI_UNSUPPORTED;
	register uint64_t x0 __asm__("x0")=closed&&check_cycle_counter()&&check_breakpoint()&&check_debug_bank()?
		UINT32_C(0x84000008):UINT32_C(0x84000009);
	__asm__ volatile("hvc #0":"+r"(x0)::"memory");
	for(;;)__asm__ volatile("wfi");
}
