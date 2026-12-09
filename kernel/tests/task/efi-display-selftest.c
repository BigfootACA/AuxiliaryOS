/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-display-test"
#include"../../uefi/providers/display/display-private.h"
#include<kernel/tests/selftest.h>
#include<mmu.h>
#include<limits.h>

static unsigned passed,failed;

#define EFI_DISPLAY_TEST_MAP_CAPACITY 4096U

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct display_fixture{
	display_device display;
	device dev;
	uint8_t pixels[64];
	bool fail_mode;
	unsigned busy_modes;
	unsigned busy_flushes;
	int flush_error;
	unsigned flushes;
	unsigned mode_calls;
}display_fixture;

static int set_mode(device*dev,const display_mode*mode){
	(void)mode;
	display_fixture*fixture=container_of(dev->data,display_fixture,display);
	fixture->mode_calls++;
	if(fixture->busy_modes){
		fixture->busy_modes--;
		return fixture->flush_error;
	}
	return fixture->fail_mode?EIO:0;
}

static int flush(device*dev,const area*dirty){
	(void)dirty;
	display_fixture*fixture=container_of(dev->data,display_fixture,display);
	fixture->flushes++;
	if(fixture->busy_flushes){
		fixture->busy_flushes--;
		return fixture->flush_error;
	}
	return 0;
}

static const display_ops ops={.set_mode=set_mode,.flush=flush};
static display_driver test_driver={.driver={.id="efi-display-test",.type=DRIVER_DISPLAY},.ops=&ops};
static const display_mode modes[]={
	{.id=0,.width=4,.height=4,.stride=16,.format=FORMAT_BGRA8888},
	{.id=1,.width=2,.height=2,.stride=8,.format=FORMAT_BGRA8888},
};

static efi_display_device*view(efi_domain*domain,uint64_t id){
	efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
	if(!state)return NULL;
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_display_device*found=NULL;
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(device->record.id==id)found=device;
	}
	mutex_unlock(&state->devices_lock);
	return found;
}

static void destroy(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy display Runtime after worker and surfaces drain");
	check(!domain->regions,"all independent framebuffer mappings/physical regions are released");
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages,"protocol and mode allocations are reclaimed");
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"refresh worker outlives its creating App but drains its own Runtime reference");
	efi_domain_unref(domain);
}

static void framebuffer_map_test(efi_domain*domain,efi_display_device*device){
	uintn_t base=mm_pinned_phys(device->region->memory),last=base+mm_pinned_size(device->region->memory)-PAGE_SIZE;
	uint8_t level=0;
	table_desc*first=mmu_lookup_map_in(domain->mm->root,base,&level);
	bool identity=first&&first->valid&&level==MMU_LAST_LEVEL&&ADDR_FROM_PAGE(first->page)==base;
	table_desc*end=mmu_lookup_map_in(domain->mm->root,last,&level);
	check(identity&&end&&end->valid&&level==MMU_LAST_LEVEL&&ADDR_FROM_PAGE(end->page)==last,"first and final framebuffer PTEs are VA equals true physical address");
	efi_memory_descriptor*map=malloc(EFI_DISPLAY_TEST_MAP_CAPACITY*sizeof(*map));
	if(!check(map!=NULL,"allocate full physical-map output for independent framebuffer descriptors"))return;
	size_t count=EFI_DISPLAY_TEST_MAP_CAPACITY;
	uintn_t key=0;
	if(check(!efi_domain_get_memory_map(domain,map,&count,&key),"read actual whole-machine map with independent framebuffer region")){
		const efi_memory_descriptor*descriptor=NULL;
		bool ordered=true;
		for(size_t i=0;i<count;i++){
			uintn_t start=map[i].physical_start.uintn;
			if(base>=start&&base-start<map[i].pages*PAGE_SIZE)descriptor=&map[i];
			if(i&&map[i-1].physical_start.uintn+map[i-1].pages*PAGE_SIZE>start)ordered=false;
		}
		check(descriptor&&descriptor->type==efi_reserved_memory_type&&(descriptor->attribute&EFI_MEMORY_WB)&&
			(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&(EFI_MEMORY_RO|EFI_MEMORY_RP|EFI_MEMORY_RUNTIME)),
			"every published framebuffer is reserved, writable cacheable and non-executable");
		check(ordered,"framebuffer overlay keeps physical map descriptors ordered and disjoint");
	}
	free(map);
}

static void blt_validation(efi_domain*domain,efi_display_device*device,uintn_t page,uintn_t foreign){
	uintn_t readonly=0;
	if(!check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ,&readonly),"allocate genuinely read-only Blt destination"))return;
	uint64_t args[10]={device->backing,readonly,efi_blt_video_to_blt_buffer,0,0,0,0,1,1,0};
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"Blt rejects read-only destinations before copying pixels");
	args[1]=foreign;
	args[2]=efi_blt_buffer_to_video;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"Blt rejects another Runtime's source buffer");
	args[2]=efi_blt_video_to_blt_buffer;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"Blt rejects another Runtime's destination buffer");
	args[1]=page;
	args[2]=efi_blt_buffer_to_video;
	args[3]=UINTN_MAX;
	args[9]=UINTN_MAX;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"Blt rejects overflowing buffer rectangle and Delta");
	args[3]=0;
	args[2]=efi_graphics_output_blt_operation_max;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"Blt rejects unknown operation enumerators");
	args[2]=efi_blt_video_fill;
	args[1]=0;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args)==EFI_INVALID_PARAMETER,"fill rejects null source even though Delta is ignored");
}

static efi_status refresh_edid(efi_domain*domain,efi_display_device*device){
	efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
	mutex_lock_uninterruptible(&state->devices_lock);
	mutex_lock_uninterruptible(&device->lock);
	efi_status status=efi_display_edid_refresh(state,device);
	mutex_unlock(&device->lock);
	mutex_unlock(&state->devices_lock);
	return status;
}

static void edid_test(efi_domain*a,efi_domain*b,efi_display_device*va,efi_display_device*vb,uintn_t page,uintn_t foreign){
	uintn_t interface=0;
	efi_display_backing*initial=(void*)mm_phys_to_virt(va->backing);
	check(efi_protocol_lookup(a,va->handle,&gEfiEdidDiscoveredProtocolGuid,&interface)==EFI_SUCCESS&&
		!initial->discovered.size&&!initial->discovered.edid,"displays without EDID publish standard zero-size null data");
	uint8_t bytes[DISPLAY_EDID_BLOCK_SIZE]={0,255,255,255,255,255,255,0};
	bytes[18]=1;
	bytes[19]=4;
	uint8_t sum=0;
	for(size_t i=0;i<sizeof(bytes);i++)sum+=bytes[i];
	bytes[sizeof(bytes)-1]=(uint8_t)-sum;
	if(!check(!display_endpoint_edid_update(va->endpoint,DISPLAY_EDID_DISCOVERED,bytes,sizeof(bytes),0),"attach checked real endpoint EDID"))return;
	if(!check(refresh_edid(a,va)==EFI_SUCCESS&&refresh_edid(b,vb)==EFI_SUCCESS,"publish EDID in independent Runtime address spaces"))return;
	efi_display_backing*pa=(void*)mm_phys_to_virt(va->backing),*pb=(void*)mm_phys_to_virt(vb->backing);
	uintn_t retained=(uintn_t)pa->discovered.edid;
	check(!efi_protocol_lookup(a,va->handle,&gEfiEdidDiscoveredProtocolGuid,&interface)&&
		interface==va->backing+offsetof(efi_display_backing,discovered),"EDID discovered is installed on the actual GOP child handle");
	check(pa->discovered.size==sizeof(bytes)&&pa->active.edid==pa->discovered.edid&&pa->active.size==sizeof(bytes),
		"active EDID uses genuine discovered data without an override");
	check(pa->discovered.edid!=pb->discovered.edid&&!efi_provider_user_range(a->mm,(uintn_t)pb->discovered.edid,1,VM_READ),
		"EDID byte copies are private to each Runtime");
	uint8_t copy[DISPLAY_EDID_BLOCK_SIZE];
	check(!mm_copy_from_user(a->mm,copy,retained,sizeof(copy))&&!memcmp(copy,bytes,sizeof(copy))&&
		!efi_provider_user_range(a->mm,retained,sizeof(copy),VM_WRITE),"EDID payload is readable, non-writable and byte-exact");
	check(efi_domain_free_pool(a,retained)==EFI_INVALID_PARAMETER&&efi_domain_free_pages(a,retained,1)==EFI_NOT_FOUND,
		"guest allocation frees cannot revoke published EDID pointers");
	bytes[12]=7;
	bytes[sizeof(bytes)-1]-=7;
	check(!display_endpoint_edid_update(va->endpoint,DISPLAY_EDID_OVERRIDE,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_HOT_PLUG),
		"platform sets a genuine replacement and independent hotplug policy");
	efi_display_state*state=efi_provider_state(a,EFI_PROVIDER_DISPLAY);
	if(!check(refresh_edid(a,va)==EFI_SUCCESS&&state->override_backing,"publish platform EDID override method"))return;
	check(pa->active.edid!=pa->discovered.edid&&pa->active.size==sizeof(bytes),"active protocol selects replacement independently of discovered metadata");
	uint64_t args[5]={state->override_backing,page+24,page,page+8,page+16};
	(void)mm_copy_to_user(a->mm,page+24,&va->handle,sizeof(va->handle));
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_SUCCESS,"GetEdid uses platform This and actual child handle");
	uintn_t result=0,size=0;
	uint32_t attributes=0;
	(void)mm_copy_from_user(a->mm,&attributes,page,sizeof(attributes));
	(void)mm_copy_from_user(a->mm,&size,page+8,sizeof(size));
	(void)mm_copy_from_user(a->mm,&result,page+16,sizeof(result));
	check(attributes==EFI_EDID_OVERRIDE_ENABLE_HOT_PLUG&&size==sizeof(bytes)&&result&&
		!mm_copy_from_user(a->mm,copy,result,sizeof(copy))&&!memcmp(copy,bytes,sizeof(copy)),"GetEdid returns exact attributes, length and caller-owned pool bytes");
	check(efi_domain_free_pool(a,result)==EFI_SUCCESS,"caller can FreePool the GetEdid result");
	args[2]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_INVALID_PARAMETER,
		"GetEdid rejects foreign Runtime output pointers");
	args[2]=(uintn_t)pa->active.edid;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_INVALID_PARAMETER,
		"GetEdid rejects read-only output pointers");
	args[2]=page;
	args[1]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_INVALID_PARAMETER,
		"GetEdid rejects foreign or unmapped child-handle storage");
	args[1]=page+24;
	(void)mm_copy_to_user(a->mm,page+24,&vb->handle,sizeof(vb->handle));
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_UNSUPPORTED,"GetEdid cannot resolve another Runtime's handle");
	(void)mm_copy_to_user(a->mm,page+24,&va->handle,sizeof(va->handle));
	check(!display_endpoint_edid_update(va->endpoint,DISPLAY_EDID_OVERRIDE,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_DONT_OVERRIDE)&&
		refresh_edid(a,va)==EFI_SUCCESS&&pa->active.edid==pa->discovered.edid,
		"DONT_OVERRIDE updates active protocol back to the discovered source");
	pa->active.edid=(void*)1;
	pa->discovered.size=1;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_SUCCESS,
		"writable protocol patches never replace private EDID policy or source bytes");
	(void)mm_copy_from_user(a->mm,&result,page+16,sizeof(result));
	(void)efi_domain_free_pool(a,result);
	check(!display_endpoint_edid_update(va->endpoint,DISPLAY_EDID_OVERRIDE,NULL,0,DISPLAY_EDID_POLICY_HOT_PLUG)&&
		refresh_edid(a,va)==EFI_SUCCESS&&efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_SUCCESS,
		"policy-only override returns attributes without inventing EDID");
	(void)mm_copy_from_user(a->mm,&size,page+8,sizeof(size));
	(void)mm_copy_from_user(a->mm,&result,page+16,sizeof(result));
	check(!size&&!result,"policy-only override returns null bytes and zero size");
	check(!display_endpoint_edid_update(va->endpoint,DISPLAY_EDID_OVERRIDE,NULL,0,0)&&
		efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_GET_EDID,args)==EFI_UNSUPPORTED,"removed platform override returns unsupported");
	check(!mm_copy_from_user(a->mm,copy,retained,sizeof(copy))&&copy[12]==0&&display_edid_valid(copy,sizeof(copy)),
		"cached immutable EDID pointer survives metadata replacement and protocol patches");
}

static void foreground_contention_test(display_fixture*fixture,efi_domain*domain,efi_display_device*device){
	efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
	const int transient[]={EBUSY,EAGAIN};
	for(unsigned i=0;i<ARRAY_SIZE(transient);i++){
		efi_display_worker_stop(state);
		unsigned before=fixture->flushes;
		fixture->busy_flushes=2;
		fixture->flush_error=transient[i];
		check(
			!efi_providers_foreground(domain)&&display_surface_active(device->surface),
			"foreground survives transient backend contention and activates the real EFI surface"
		);
		check(
			!fixture->busy_flushes&&fixture->flushes>=before+3,
			"foreground retries actual failed refreshes before reporting presentation success"
		);
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		bool worker=state->worker_present;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		check(worker,"contended foreground still starts the direct-framebuffer refresh worker");
	}
	efi_display_worker_stop(state);
	unsigned before=fixture->flushes;
	fixture->busy_flushes=1;
	fixture->flush_error=EIO;
	check(
		efi_providers_foreground(domain)==EIO&&fixture->flushes==before+1,
		"permanent backend errors propagate immediately without retries"
	);
	bool other_active=false;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(other,l,efi_display_device,node);
		if(other!=device&&other->surface&&display_surface_active(other->surface))other_active=true;
	}
	mutex_unlock(&state->devices_lock);
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	bool worker=state->worker_present;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	check(worker==other_active,"a failed output still permits refresh of another successfully activated display");
	efi_display_worker_stop(state);
	fixture->busy_flushes=UINT_MAX;
	fixture->flush_error=EBUSY;
	check(
		efi_providers_foreground(domain)==ETIMEDOUT,
		"permanently busy foreground has a finite deadline and never reports presentation success"
	);
	flags=spinlock_lock_irqsave(&state->worker_lock);
	worker=state->worker_present;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	check(worker==other_active,"a timed-out output does not suppress refresh of the healthy display");
	efi_display_worker_stop(state);
	fixture->busy_flushes=0;
	fixture->flush_error=0;
}

static void composition_retry_test(
	display_fixture*fixture,efi_domain*domain,efi_display_device*device,uintn_t page
){
	efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
	uint64_t args[10]={device->backing,1};
	fixture->busy_modes=2;
	fixture->flush_error=EBUSY;
	efi_status status=efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args);
	check(status==EFI_SUCCESS&&fixture->busy_modes==0&&device->current==1,
		"GOP SetMode retries injected composition contention before publishing the new surface");
	args[1]=page;
	args[2]=efi_blt_video_fill;
	args[3]=args[4]=args[5]=args[6]=0;
	args[7]=args[8]=1;
	args[9]=0;
	uint32_t fill=UINT32_C(0x00112233);
	(void)mm_copy_to_user(domain->mm,page,&fill,sizeof(fill));
	fixture->busy_flushes=2;
	status=efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_BLT,args);
	check(status==EFI_SUCCESS&&fixture->busy_flushes==0,
		"GOP Blt retries refresh contention before returning success");
	efi_display_worker_stop(state);
	fixture->busy_modes=0;
	fixture->busy_flushes=0;
	fixture->flush_error=0;
}

static void isolated_test(void){
	display_fixture*fixture=zalloc(sizeof(*fixture));
	efi_domain*a=NULL,*b=NULL;
	efi_display_device*va=NULL,*vb=NULL;
	uintn_t page=0,other=0;
	if(!check(fixture!=NULL,"allocate real display fixture"))return;
	fixture->dev.data=&fixture->display;
	fixture->dev.driver=&test_driver.driver;
	strlcpy(fixture->dev.id,"efi-display-test",sizeof(fixture->dev.id));
	if(!check(!display_device_init(&fixture->display,&fixture->dev,fixture->pixels,sizeof(fixture->pixels),modes,2,0),"register actual display modes"))goto done;
	display_record record;
	(void)display_endpoint_record_get(fixture->display.endpoint,&record);
	a=efi_domain_create(9,EFI_EXECUTION_EL0);
	b=efi_domain_create(9,EFI_EXECUTION_EL0);
	if(!check(a&&b&&!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"publish GOP in two real independent Runtime address spaces"))goto done;
	va=view(a,record.id);
	vb=view(b,record.id);
	if(!check(va&&vb,"same display endpoint publishes private GOP views"))goto done;
	efi_display_backing*initial=(void*)mm_phys_to_virt(va->backing);
	efi_display_device_path*path=(void*)initial->path;
	check(initial->mode.mode==0&&initial->info.width==4&&va->region&&
		initial->mode.fb_base.uintn==mm_pinned_phys(va->region->memory)&&initial->mode.fb_size==4U*4U*4U&&
		initial->info.format==PIXEL_BGRA8888,
		"a backend without native framebuffer handoff still publishes its presented buffer as a linear framebuffer");
	check(path->header.type==HARDWARE_DEVICE_PATH&&path->header.sub_type==HW_VENDOR_DP&&
		path->header.length==sizeof(*path)&&path->endpoint==va->record.id&&
		path->bus_address==va->record.bus_address&&path->bus_length==va->record.bus_length&&
		!strcmp(path->physical_path,va->record.physical_path)&&!strcmp(path->bus_path,va->record.bus_path),
		"GOP DevicePath carries the immutable endpoint, physical path and backing bus identity");
	check(!fixture->mode_calls&&!display_surface_active(va->surface)&&!display_surface_active(vb->surface),
		"background Runtime publication never switches hardware mode or foreground surfaces");
	foreground_contention_test(fixture,a,va);
	check(!efi_providers_foreground(a)&&display_surface_active(va->surface),"actual App foreground hook activates the initial surface");
	if(!check(!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&page)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&other),"allocate isolated protocol argument pages"))goto done;
	composition_retry_test(fixture,a,va,page);
	edid_test(a,b,va,vb,page,other);
	uint64_t args[10]={va->backing,0};
	check(!efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args),"select first Runtime framebuffer");
	args[0]=vb->backing;
	check(!efi_provider_invoke(b,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args),"select second Runtime framebuffer");
	if(!check(va->region&&vb->region,"real object-owned framebuffers exist"))goto done;
	uintn_t pa=mm_pinned_phys(va->region->memory),pb=mm_pinned_phys(vb->region->memory);
	framebuffer_map_test(a,va);
	blt_validation(a,va,page,other);
	check(
		pa!=pb&&!efi_provider_user_range(a->mm,pb,1,VM_READ)&&!efi_provider_user_range(b->mm,pa,1,VM_READ),
		"physical framebuffer mappings are isolated"
	);
	check(
		efi_domain_free_pages(a,pa,1)==EFI_NOT_FOUND&&efi_domain_free_pool(a,pa)==EFI_INVALID_PARAMETER,
		"guest frees cannot release framebuffer ownership"
	);
	uint32_t color=UINT32_C(0x001bc954),readback=0;
	check(!mm_copy_to_user(a->mm,pa,&color,sizeof(color)),"write real physical framebuffer through its identity user mapping");
	check(!mm_copy_from_user(b->mm,&readback,pb,sizeof(readback))&&!readback,"peer framebuffer remains unchanged");
	args[0]=vb->backing;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args)==EFI_INVALID_PARAMETER,"foreign Runtime This is rejected");
	args[0]=va->backing;
	args[1]=0;
	args[2]=page;
	args[3]=other;
	check(
		efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_QUERY_MODE,args)==EFI_INVALID_PARAMETER,
		"foreign QueryMode output is rejected before pool allocation"
	);
	args[3]=page+8;
	check(!efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_QUERY_MODE,args),"QueryMode returns real pool ownership");
	uintn_t pool=0;
	(void)mm_copy_from_user(a->mm,&pool,page+8,sizeof(pool));
	check(!efi_domain_free_pool(a,pool),"QueryMode result can be freed by FreePool");
	efi_display_backing*public=(void*)mm_phys_to_virt(va->backing);
	public->protocol.mode=(void*)1;
	public->mode.fb_base.uintn=1;
	args[1]=1;
	args[2]=args[3]=0;
	check(!efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args)&&public->protocol.mode==(void*)1&&
		public->mode.fb_base.uintn==mm_pinned_phys(va->region->memory)&&public->mode.fb_size==2U*2U*4U&&
		public->info.format==PIXEL_BGRA8888,
		"SetMode republishes the real framebuffer over a patched mode, never address 0");
	(void)mm_copy_from_user(a->mm,&readback,pa,sizeof(readback));
	check(!readback,"successful SetMode clears its visible framebuffer to black");
	fixture->fail_mode=true;
	args[1]=0;
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args)==EFI_DEVICE_ERROR&&va->current==1,
		"backend failure preserves previous private mode and framebuffer");
	fixture->fail_mode=false;
	check(!display_device_unregister(&fixture->display),"display unplug synchronously detaches every Runtime layer");
	check(efi_provider_invoke(a,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_SET_MODE,args)==EFI_DEVICE_ERROR,"unplugged GOP methods cannot access old hardware");
	check(!mm_copy_to_user(a->mm,pa,&color,sizeof(color)),"cached framebuffer remains owned memory after hardware unplug");
done:
	destroy(a);
	destroy(b);
	if(fixture->display.registered)check(!display_device_unregister(&fixture->display),"drain registered fixture before backend free");
	free(fixture);
}

static void release(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native GOP Runtime"))return;
	char*argv[]={"/efi/gop-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-gop-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(check(child!=NULL,"load actual native ten-argument GOP/physical framebuffer fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start native GOP probe");
			user_task_discard(child);
		}else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native Blt and host-observed direct physical framebuffer pass");
		task_put(pin);
		efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
		if(state)for(list*l=list_first(state->devices);l;l=list_next(l)){
			container_val(device,l,efi_display_device,node);
			if(device->present&&device->region)framebuffer_map_test(domain,device);
		}
	}
	destroy(domain);
}

static int display_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/gop-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	isolated_test();
	native_test();
	log_info("EFI display self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_display,"efi-display","EFI GOP framebuffer and native display services",
	display_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
