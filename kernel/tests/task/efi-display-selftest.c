/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-display-test"
#include"../../uefi/providers/display/display-private.h"
#include<kernel/tests/selftest.h>
#include<mmu.h>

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
	unsigned flushes;
}display_fixture;

static int set_mode(device*dev,const display_mode*mode){
	(void)mode;
	display_fixture*fixture=container_of(dev->data,display_fixture,display);
	return fixture->fail_mode?EIO:0;
}

static int flush(device*dev,const area*dirty){
	(void)dirty;
	display_fixture*fixture=container_of(dev->data,display_fixture,display);
	fixture->flushes++;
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
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"refresh worker outlives its creating App but drains its own Runtime reference");
	efi_domain_unref(domain);
}

static void framebuffer_map_test(efi_domain*domain,efi_display_device*device){
	uintn_t base=mm_pinned_phys(device->region->memory),last=base+mm_pinned_size(device->region->memory)-PAGE_SIZE;
	uint8_t level=0;
	table_desc*first=mmu_lookup_map_in(domain->mm->root,base,&level);
	bool identity=first&&first->valid&&level==3&&ADDR_FROM_PAGE(first->page)==base;
	table_desc*end=mmu_lookup_map_in(domain->mm->root,last,&level);
	check(identity&&end&&end->valid&&level==3&&ADDR_FROM_PAGE(end->page)==last,"first and final framebuffer PTEs are VA equals true physical address");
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
		check(descriptor&&descriptor->type==efi_loader_data&&(descriptor->attribute&EFI_MEMORY_WB)&&
			(descriptor->attribute&EFI_MEMORY_XP)&&!(descriptor->attribute&(EFI_MEMORY_RO|EFI_MEMORY_RP|EFI_MEMORY_RUNTIME)),
			"framebuffer describes real writable cacheable non-executable LoaderData outside the allocation arena");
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

static void isolated_test(void){
	display_fixture*fixture=zalloc(sizeof(*fixture));
	efi_domain*a=NULL,*b=NULL;
	efi_display_device*va=NULL,*vb=NULL;
	uintn_t page=0,other=0;
	if(!check(fixture!=NULL,"allocate real display fixture"))return;
	fixture->dev.data=&fixture->display;
	fixture->dev.driver=&test_driver.driver;
	fixture->dev.status=DEVICE_STARTED;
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
	if(!check(!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&page)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&other),"allocate isolated protocol argument pages"))goto done;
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
		public->mode.fb_base.uintn==pa&&public->mode.fb_size==16,"mode patches remain writable without replacing private backing or physical address");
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

REGISTER_DRIVER_SELFTEST(efi_display,"efi-display","EFI GOP framebuffer and native display services",display_selftest,SELFTEST_ALLOW_ENODEV);
