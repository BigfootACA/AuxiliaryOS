/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-native-test"
#include"../../kexec/kexec-private.h"
#include"../../kexec/linux/linux-private.h"
#include<kernel/core/sections.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct reader_context{
	unsigned calls;
	unsigned fail_call;
}reader_context;

typedef struct fake_file{
	const uint8_t*data;
	size_t size;
}fake_file;

static int fake_get_size(file*fo,size_t*size){
	fake_file*input=fo->userdata;
	*size=input->size;
	return 0;
}

static int fake_read(file*fo,void*buffer,size_t length,size_t*reads,off_t*position){
	fake_file*input=fo->userdata;
	if(!position||*position<0||(uint64_t)*position>input->size)return EINVAL;
	size_t count=MIN(length,input->size-(size_t)*position);
	memcpy(buffer,input->data+(size_t)*position,count);
	*position+=count;
	if(reads)*reads=count;
	return 0;
}

static const file_operations fake_file_ops={
	.read=fake_read,
	.get_size=fake_get_size,
};

static void*test_fdt(bool memory){
	void*tree=calloc(1,4096);
	if(!tree)return NULL;
	if(fdt_create_empty_tree(tree,4096)||
		fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2))goto fail;
	if(memory){
		int node=fdt_add_subnode(tree,0,"memory@90000000");
		fdt32_t reg[]={0,cpu_to_fdt32(0x90000000),0,cpu_to_fdt32(0x100000)};
		if(node<0||fdt_setprop_string(tree,node,"device_type","memory")||
			fdt_setprop(tree,node,"reg",reg,sizeof(reg)))goto fail;
	}
	return tree;
fail:
	free(tree);
	return NULL;
}

static void*test_fdt_existing_reserved(void){
	void*tree=test_fdt(true);
	int parent;
	fdt32_t ranges[6]={0};
	if(!tree)return NULL;
	parent=fdt_add_subnode(tree,0,"reserved-memory");
	if(parent<0||fdt_setprop(tree,parent,"ranges",ranges,sizeof(ranges))){
		free(tree);
		return NULL;
	}
	return tree;
}

static void*test_fdt_empty_then_memory(void){
	void*tree=test_fdt(true);
	if(!tree)return NULL;
	int node=fdt_path_offset(tree,"/memory@90000000");
	fdt32_t reg[]={0,0,0,0,0,cpu_to_fdt32(0x90000000),0,cpu_to_fdt32(0x100000)};
	fdt32_t pad[16]={0};
	if(node<0||fdt_setprop(tree,node,"test,pad",pad,sizeof(pad))||
		fdt_delprop(tree,node,"reg")||fdt_setprop(tree,node,"reg",reg,sizeof(reg))){
		free(tree);
		return NULL;
	}
	return tree;
}

static void*test_image(size_t*length){
	uint8_t*bytes=calloc(1,PAGE_SIZE);
	if(!bytes)return NULL;
	arm64_image_header header={
		.image_size=PAGE_SIZE,
		.flags=ARM64_IMAGE_ANY_PHYSICAL_BASE,
		.magic=ARM64_IMAGE_MAGIC,
	};
	memcpy(bytes,&header,sizeof(header));
	*length=PAGE_SIZE;
	return bytes;
}

static int build_file(const void*tree,kexec_linux_image**image){
	fd_table*saved=task_current()->files,*temporary=NULL;
	if(!saved){
		temporary=fdtable_new();
		if(!temporary)return ENOMEM;
		task_current()->files=temporary;
	}
	size_t length=0;
	uint8_t*bytes=test_image(&length);
	fake_file input={.data=bytes,.size=length};
	file*fo=bytes?file_new():NULL;
	int error=bytes?0:ENOMEM,descriptor=-1;
	if(fo){
		fo->flags=FILE_READ;
		fo->ops=&fake_file_ops;
		fo->userdata=&input;
		descriptor=fd_install(fo,0,0);
		if(descriptor<0)error=-descriptor;
	}else if(!error)error=errno?:ENOMEM;
	void*saved_fdt=fdt_virt_address;
	fdt_virt_address=(void*)tree;
	if(!error)error=kexec_linux_build_file(NULL,descriptor,-1,0,0,KEXEC_FILE_NO_INITRAMFS,image);
	fdt_virt_address=saved_fdt;
	if(descriptor>=0)fd_close(descriptor);
	free(bytes);
	if(temporary){
		task_current()->files=NULL;
		fdtable_unref(temporary);
	}
	return error;
}

static const void*image_dtb(kexec_linux_image*image,size_t*size){
	uint64_t address=kexec_plan_target(image->plan)->registers[0];
	for(size_t i=0;i<image->plan->segment_count;i++){
		kexec_staged_segment*segment=image->plan->segments+i;
		if(segment->target==address){
			*size=segment->size;
			return mm_pinned_data(segment->memory);
		}
	}
	return NULL;
}

static bool has_reserved_range(const void*tree,uint64_t wanted_base,uint64_t wanted_size){
	int parent=fdt_path_offset(tree,"/reserved-memory");
	if(parent<0)return false;
	int address_cells=fdt_address_cells(tree,0),size_cells=fdt_size_cells(tree,0);
	int length;
	const fdt32_t*property=fdt_getprop(tree,parent,"#address-cells",&length);
	if(property&&length==(int)sizeof(*property))address_cells=(int)fdt32_to_cpu(*property);
	property=fdt_getprop(tree,parent,"#size-cells",&length);
	if(property&&length==(int)sizeof(*property))size_cells=(int)fdt32_to_cpu(*property);
	if(address_cells<1||size_cells<1)return false;
	int node;
	fdt_for_each_subnode(node,tree,parent){
		int length;
		int tuple=address_cells+size_cells;
		int stride=tuple*sizeof(fdt32_t);
		const fdt32_t*reg=fdt_getprop(tree,node,"reg",&length);
		if(!reg||length<stride||length%stride)continue;
		for(int at=0;at<length/(int)sizeof(fdt32_t);at+=tuple){
			uint64_t base=0,size=0;
			for(int cell=0;cell<address_cells;cell++)base=(base<<32)|fdt32_to_cpu(reg[at+cell]);
			for(int cell=0;cell<size_cells;cell++)size=(size<<32)|fdt32_to_cpu(reg[at+address_cells+cell]);
			if(base==wanted_base&&size==wanted_size)return true;
		}
	}
	return false;
}

static int pattern_reader(void*context,size_t offset,void*buffer,size_t size){
	reader_context*reader=context;
	if(++reader->calls==reader->fail_call)return EIO;
	for(size_t index=0;index<size;index++)((uint8_t*)buffer)[index]=(uint8_t)(offset+index);
	return 0;
}

static int prepare(kexec_plan*plan,void*context){
	(void)context;
	size_t count=0;
	return kexec_plan_moves(plan,&count)&&count?0:EIO;
}

static int quiesce(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	return 0;
}

static void release(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
}

static void commit(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	panic("native core test committed its mock backend");
}

static const kexec_backend_ops mock_backend={
	.name="native-core-test",
	.capabilities=KEXEC_BACKEND_ARM64_RAW|KEXEC_BACKEND_ARM64_IMAGE|KEXEC_BACKEND_EL1|KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|
		KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=prepare,
	.quiesce=quiesce,
	.rollback=release,
	.release=release,
	.commit=commit,
};

static void stream_and_entry(void){
	mm_pinned_region*destination=mm_pinned_alloc(2);
	kexec_plan*plan=NULL;
	if(!check(destination!=NULL,"retain a real destination fixture"))return;
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_RAW,.level=KEXEC_LEVEL_EL1,.pc=mm_pinned_phys(destination)};
	plan=kexec_plan_create(&target);
	if(!check(plan!=NULL,"create a distinct raw ARM64 entry"))goto done;
	const uint8_t prefix[]={0x5a,0x31,0x42,0x63};
	if(!check(!kexec_plan_stage(plan,target.pc,prefix,sizeof(prefix),PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE),"snapshot the entry prefix"))goto done;
	reader_context reader={.fail_call=2};
	int error=kexec_plan_stage_read(
		plan,target.pc+PAGE_SIZE,pattern_reader,&reader,3*PAGE_SIZE-17,3*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE
	);
	check(error==EIO&&reader.calls==2,"a later streaming read propagates its concrete error");
	check(plan->segment_count==1&&plan->staged_bytes==PAGE_SIZE,"a failed stream rolls back every new segment and its byte accounting");
	check(!memcmp(mm_pinned_data(plan->segments[0].memory),prefix,sizeof(prefix)),"a failed stream preserves earlier staged contents");
	reader=(reader_context){0};
	error=kexec_plan_stage_read(
		plan,target.pc+PAGE_SIZE,pattern_reader,&reader,3*PAGE_SIZE-17,3*PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE
	);
	if(!check(!error&&plan->staged_bytes==4*PAGE_SIZE,"the same destination can be retried after streaming failure"))goto done;
	bool matching=true;
	for(size_t index=1;index<plan->segment_count;index++){
		kexec_staged_segment*segment=plan->segments+index;
		const uint8_t*bytes=mm_pinned_data(segment->memory);
		size_t offset=(size_t)(segment->target-target.pc-PAGE_SIZE);
		for(size_t at=0;at<segment->size;at++){
			uint8_t expected=offset+at<3*PAGE_SIZE-17?(uint8_t)(offset+at):0;
			if(bytes[at]!=expected)matching=false;
		}
	}
	check(matching,"stream offsets and the final zero-filled BSS tail are exact");
	check(!kexec_target_validate(plan),"raw entry accepts zero x0 without a fabricated DTB");
	plan->target.kind=KEXEC_ENTRY_ARM64_IMAGE;
	check(kexec_target_validate(plan)==EINVAL,"Image entry still requires its actual DTB");
	plan->target.kind=KEXEC_ENTRY_ARM64_RAW;
	plan->target.registers[0]=1;
	check(kexec_target_validate(plan)==EINVAL,"raw Linux entry refuses an unexpected register argument");
	plan->target.registers[0]=0;
	plan->target.translated=true;
	check(kexec_target_validate(plan)==EINVAL,"raw entry cannot borrow a translated continuation regime");
	plan->target.translated=false;
	kexec_backend_ops missing=mock_backend;
	missing.capabilities&=~KEXEC_BACKEND_ARM64_RAW;
	check(kexec_plan_prepare(plan,&missing,NULL)==ENOTSUP,"a continuation backend cannot silently accept a raw entry");
	check(!kexec_plan_prepare(plan,&mock_backend,NULL),"a declared raw backend can prepare the independent relocation list");
done:
	if(plan)check(!kexec_plan_destroy(plan),"cancel and release the staged raw test plan");
	mm_pinned_unref(destination);
}

static void large_stage(void){
	const size_t length=129U*1024U*1024U;
	if(mm_get_heap_size()<4*length)return;
	memory_map range;
	bool found=false;
	for(size_t index=0;mm_get_phy_map_item(&range,MEM_HEAP,index);index++){
		if(range.size>=length){
			found=true;
			break;
		}
	}
	if(!found)return;
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_RAW,.level=KEXEC_LEVEL_EL1,.pc=range.base};
	kexec_plan*plan=kexec_plan_create(&target);
	if(!check(plan!=NULL,"prepare an image larger than the former fixed128MiB budget"))return;
	int error=kexec_plan_stage_read(plan,range.base,NULL,NULL,0,length,KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE);
	if(check(!error,"real RAM budgeting permits a129MiB zero-filled image on a sufficiently large guest")){
		bool zero=true;
		for(size_t index=0;index<plan->segment_count;index++){
			kexec_staged_segment*segment=plan->segments+index;
			const uint8_t*data=mm_pinned_data(segment->memory);
			if(data[0]||data[segment->size-1])zero=false;
		}
		check(zero&&plan->staged_bytes==length,"large-image source pages retain zeroed data and complete accounting");
	}
	check(!kexec_plan_destroy(plan),"large-image staging can be unloaded before any hardware transition");
}

static void reserved_range(void){
	memory_map range;
	if(!mm_get_phy_map_item(&range,MEM_HEAP,0)||!range.size||range.size<PAGE_SIZE*2)return;
	uint64_t base=range.base;
	check(!kexec_reserve_physical(base+PAGE_SIZE,PAGE_SIZE),"reserve one physical page for the relocation guard");
	check(!kexec_physical_reserved_range(base,PAGE_SIZE),"outside reservations remains writable destination space");
	check(kexec_physical_reserved_range(base+PAGE_SIZE/2,PAGE_SIZE),"partial overlap is rejected");
	check(kexec_physical_reserved_range(base,PAGE_SIZE*2),"a complete range covering the reservation is rejected");
	const uint8_t source='R';
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_RAW,.level=KEXEC_LEVEL_EL1,.pc=base};
	kexec_plan*plan=kexec_plan_create(&target);
	check(plan!=NULL,"create a relocation plan for reserved destination");
	if(plan){
		check(kexec_plan_stage(plan,base+PAGE_SIZE,&source,1,PAGE_SIZE,KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE)==EFAULT,
			"the staging API rejects a reserved relocation destination");
		check(!kexec_plan_destroy(plan),"release the reserved destination plan");
	}
}

static void control_exclusion(void){
	memory_map range;
	if(!mm_get_phy_map_item(&range,MEM_HEAP,0)||range.size<8*SIZE_1MB)return;
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_RAW,.level=KEXEC_LEVEL_EL1,.pc=range.base};
	kexec_plan*plan=kexec_plan_create(&target);
	if(!check(plan!=NULL,"prepare target exclusions for a physical control island"))return;
	size_t excluded=round_down((size_t)(range.size/2),PAGE_SIZE);
	plan->segments[0]=(kexec_staged_segment){.target=range.base,.size=excluded};
	plan->segment_count=1;
	mm_pinned_region*memory=kexec_alloc_outside_targets(plan,4);
	if(check(memory!=NULL,"allocate directly from RAM outside a large target interval")){
		uint64_t address=mm_pinned_phys(memory);
		check(address%(16*PAGE_SIZE)==0,"the physical control island retains its required alignment");
		check(!kexec_ranges_overlap(address,mm_pinned_size(memory),range.base,excluded),"control bytes cannot be overwritten by the prepared target");
	}
	mm_pinned_unref(memory);
	plan->segment_count=0;
	check(!kexec_plan_destroy(plan),"release the control-exclusion fixture");
}

static void file_without_memory(void){
	void*tree=test_fdt(false);
	kexec_linux_image*image=NULL;
	if(!check(tree!=NULL,"build an EFI transport tree without memory banks"))return;
	int error=build_file(tree,&image);
	check(error==ENOTSUP&&!image,"native Image loading rejects a DTB that publishes no usable RAM");
	kexec_linux_image_destroy(image);
	free(tree);
}

static void file_second_memory_bank(void){
	void*tree=test_fdt_empty_then_memory();
	kexec_linux_image*image=NULL;
	if(!check(tree!=NULL,"build a DTB whose first memory tuple is empty"))return;
	int error=build_file(tree,&image);
	check(!error&&image,"accept a later usable memory tuple after an empty one");
	kexec_linux_image_destroy(image);
	free(tree);
}

static void file_live_reserved_ranges(void){
	const uint64_t reserved=UINT64_C(0x300000000);
	const uint64_t firmware=UINT64_C(0x310000000);
	const size_t size=2*PAGE_SIZE;
	memory_map reserved_map={.base=reserved,.size=size,.type=MEM_RESERVED,.flags.num=MEM_FLAG_RW};
	memory_map firmware_map={.base=firmware,.size=size,.type=MEM_FIRMWARE,.flags.num=MEM_FLAG_READABLE};
	void*tree=test_fdt(true);
	kexec_linux_image*image=NULL;
	strlcpy(reserved_map.name,"kexec-test-reserved",sizeof(reserved_map.name));
	strlcpy(firmware_map.name,"kexec-test-firmware",sizeof(firmware_map.name));
	if(!check(tree!=NULL,"build a hardware tree for live-map reservations"))return;
	if(!check(!mm_add_phy_mem(&reserved_map),"add a live MEM_RESERVED range"))goto done;
	if(!check(!mm_add_phy_mem(&firmware_map),"add a live MEM_FIRMWARE range"))goto done;
	int error=build_file(tree,&image);
	if(check(!error&&image,"load a native Image with live reserved and firmware ranges")){
		size_t dtb_size=0;
		const void*dtb=image_dtb(image,&dtb_size);
		check(dtb&&!fdt_check_full(dtb,dtb_size),"locate the staged DTB with live reservations");
		check(has_reserved_range(dtb,reserved,size)&&has_reserved_range(dtb,firmware,size),
			"publish every live MEM_RESERVED and MEM_FIRMWARE range");
	}
done:
	kexec_linux_image_destroy(image);
	free(tree);
}

static void file_reserved_memory(void){
	const uint64_t base=UINT64_C(0x400000000),size=3*PAGE_SIZE;
	void*tree=test_fdt_existing_reserved();
	kexec_linux_image*image=NULL;
	if(!check(tree!=NULL,"build a hardware tree with a memory bank"))return;
	if(!check(!kexec_reserve_physical(base,size),"register a cross-handoff physical reservation"))goto done;
	int error=build_file(tree,&image);
	if(check(!error&&image,"load a native Image through the reserved-memory fixture")){
		size_t dtb_size=0;
		const void*dtb=image_dtb(image,&dtb_size);
		check(dtb&&!fdt_check_full(dtb,dtb_size),"locate a complete staged DTB");
		check(has_reserved_range(dtb,base,size),"publish cross-handoff reservations as static reserved-memory");
	}
done:
	kexec_linux_image_destroy(image);
	free(tree);
}

static void file_late_physical_range(void){
	const uint64_t base=UINT64_C(0x320000000),size=2*PAGE_SIZE;
	memory_map late={.base=base,.size=size,.type=MEM_FIRMWARE,.flags.num=MEM_FLAG_READABLE};
	void*tree=test_fdt(true);
	kexec_linux_image*image=NULL;
	strlcpy(late.name,"kexec-test-late-firmware",sizeof(late.name));
	if(!check(tree!=NULL,"build a tree for a late physical-map update"))return;
	if(!check(!build_file(tree,&image)&&image,"stage an image before a physical-map update"))goto done;
	if(check(!kexec_plan_prepare(image->plan,&mock_backend,NULL),
		"prepare an unchanged staged image")){
		int error=0;
		for(unsigned attempt=0;;attempt++){
			error=kexec_plan_quiesce(image->plan);
			if(error!=EBUSY||attempt>=1000U)break;
			if(kexec_plan_prepare(image->plan,&mock_backend,NULL))break;
			task_yield();
		}
		check(!error,"quiesce an unchanged staged image");
	}
	kexec_linux_image_destroy(image);
	image=NULL;
	if(!check(!build_file(tree,&image)&&image,"stage a second image before a late update"))goto done;
	if(!check(!mm_add_phy_mem(&late),"register firmware memory after image staging"))goto done;
	if(check(!kexec_plan_prepare(image->plan,&mock_backend,NULL),
		"prepare the staged image after the physical-map update")){
		int error=0;
		for(unsigned attempt=0;;attempt++){
			error=kexec_plan_quiesce(image->plan);
			if(error!=EBUSY||attempt>=1000U)break;
			if(kexec_plan_prepare(image->plan,&mock_backend,NULL))break;
			task_yield();
		}
		check(error==ESTALE,
			"reject quiesce when the physical reservation snapshot is stale");
	}
done:
	kexec_linux_image_destroy(image);
	free(tree);
}

static bool layout_overlaps_reservation(const kexec_linux_layout*layout){
	return (layout->kernel_size&&kexec_physical_reserved_range(layout->kernel,layout->kernel_size))||
		(layout->initrd_size&&kexec_physical_reserved_range(layout->initrd,layout->initrd_size))||
		(layout->dtb_size&&kexec_physical_reserved_range(layout->dtb,layout->dtb_size));
}

static void layout_reservation(void){
	arm64_image_header header={.image_size=PAGE_SIZE};
	kexec_linux_layout first={0},next={0};
	int error=kexec_linux_find_layout(&header,0,PAGE_SIZE,&first);
	if(!check(!error,"find the first valid native Image layout"))return;
	if(!check(!kexec_reserve_physical(first.kernel,PAGE_SIZE),
		"reserve the first layout's kernel target"))return;
	error=kexec_linux_find_layout(&header,0,PAGE_SIZE,&next);
	check(!error&&next.kernel!=first.kernel,"relayout around an independently reserved target page");
	check(!layout_overlaps_reservation(&next),"the replacement layout avoids every physical reservation");
}

static int selftest(void){
	passed=failed=0;
	stream_and_entry();
	large_stage();
	reserved_range();
	control_exclusion();
	file_without_memory();
	file_second_memory_bank();
	file_live_reserved_ranges();
	file_reserved_memory();
	layout_reservation();
	file_late_physical_range();
	log_info("native kexec core self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kexec_native_core,"kexec-native-core","Raw entry, streamed snapshots and physical control exclusions",selftest,SELFTEST_DEFAULT);
