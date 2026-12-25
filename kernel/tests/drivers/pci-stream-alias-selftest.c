// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "pci-stream-alias-test"
#include "../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include "../../drivers/soc/iommu/iommu-core.h"
#include "../../drivers/pci/pci-internal.h"
#include "../../drivers/base/dma/dma-private.h"
#include <kernel/mm/memory.h>
#include <kernel/tests/selftest.h>
#include <stdio.h>

typedef struct alias_fixture{
	pci_host_bridge host;
	arm_smmu_hw hw;
	arm_smmu_stream streams[8];
	iommu_provider provider;
	device*owner,*smmu;
	fdt tree;
	uint64_t storage[1024];
	uint32_t registers[0x10000/4];
	uint8_t config[5][PCI_CFG_SPACE_SIZE];
	pci_dev*endpoints[4];
	int coherent_node,noncoherent_node;
	unsigned remap_calls;
	unsigned checks,failed;
	bool remap_fail,remap_live;
	bool registered;
	bool race_entered,race_release;
	device*fail_attach;
	unsigned flushes;
	int direct_a,direct_b;
}alias_fixture;

static alias_fixture fixtures[2];
static alias_fixture*direct_fixture;
static alias_fixture*remap_fixture;
static iommu_ops alias_ops;
static bool running;
static const arm_smmu_profile alias_profile={.version=ARM_SMMU_V2};
static const driver alias_driver={.id="pci-alias-ram",.name="PCI alias RAM fixture",.type=DRIVER_GENERIC};

static void alias_test_notify(device*dev,dma_iommu_test_event event,void*data){
	alias_fixture*t=data;
	if(!t||dev!=t->owner||event!=DMA_IOMMU_TEST_MAP_STARTED)return;
	t->race_entered=true;
	while(!t->race_release)task_msleep(1);
}

static int alias_attach(iommu_domain*domain,device*consumer,const iommu_fwspec*specs,unsigned count){
	if(direct_fixture&&direct_fixture->fail_attach==consumer)return EIO;
	return smmu_ops.attach_dev(domain,consumer,specs,count);
}

static void alias_flush_all(iommu_domain*domain){
	if(direct_fixture)direct_fixture->flushes++;
	smmu_ops.flush_all(domain);
}

static int alias_remap(
	iommu_domain*domain,uint64_t iova,uint64_t paddr,size_t size,
	unsigned old_prot,unsigned new_prot
){
	alias_fixture*t=remap_fixture;
	if(t){
		t->remap_calls++;
		if(!smmu_ops.iova_to_phys||
			smmu_ops.iova_to_phys(domain,iova)!=paddr)t->remap_live=false;
		if(t->remap_fail)return EIO;
	}
	return smmu_ops.remap(domain,iova,paddr,size,old_prot,new_prot);
}

#define check(t,condition,message) do{ \
	(t)->checks++; \
	if(!(condition)){(t)->failed++;log_error("%s",message);r=EIO;goto out;} \
}while(0)

static int alias_index(uint8_t bus,uint8_t devfn){
	if(!bus&&!devfn)return 0;
	if(bus==1&&!(devfn&7)&&devfn<=24)return 1+(devfn>>3);
	return -1;
}

static int alias_read(pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value){
	alias_fixture*t=host->sysdata;
	int index=alias_index(bus,devfn);
	if(where+size>PCI_CFG_SPACE_SIZE)return EINVAL;
	*value=UINT32_MAX;
	if(index>=0){*value=0;memcpy(value,t->config[index]+where,size);}
	return 0;
}

static int alias_write(pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value){
	alias_fixture*t=host->sysdata;
	int index=alias_index(bus,devfn);
	if(where+size>PCI_CFG_SPACE_SIZE)return EINVAL;
	if(index<0||(where>=0x10&&where<0x28&&!(index==0&&where>=0x18&&where<0x1c))||
		where==0x30||where==0x38)return 0;
	memcpy(t->config[index]+where,&value,size);
	return 0;
}

static int alias_tree(alias_fixture*t,bool masked){
	fdt32_t map[20];
	int node;
	t->tree=t->storage;
	if(fdt_create_empty_tree(t->tree,sizeof(t->storage)))return EIO;
	if(fdt_setprop_u32(t->tree,0,"#address-cells",2)||
		fdt_setprop_u32(t->tree,0,"#size-cells",2))return EIO;
	for(unsigned i=0;i<2;i++){
		fdt32_t reg[]={0,cpu_to_fdt32(i?0x902000:0x900000),0,cpu_to_fdt32(i?0x2000:0x1000)};
		fdt32_t addresses[]={cpu_to_fdt32(0x7f001020),0,cpu_to_fdt32(0x900000),0,cpu_to_fdt32(0x1000),
			cpu_to_fdt32(0x7f001021),0,cpu_to_fdt32(0x900000),0,cpu_to_fdt32(0x1000)};
		if(i)addresses[2]=cpu_to_fdt32(0x902000),addresses[4]=cpu_to_fdt32(0x2000),
			addresses[7]=cpu_to_fdt32(0x902000),addresses[9]=cpu_to_fdt32(0x2000);
		node=fdt_add_subnode(t->tree,0,i?"direct-private":"direct-shared");
		if(node<0||fdt_setprop_u32(t->tree,node,"phandle",0x7f001030+i)||
			fdt_setprop(t->tree,node,"reg",reg,sizeof(reg))||
			fdt_setprop(t->tree,node,"iommu-addresses",addresses,sizeof(addresses)))return EIO;
		node=fdt_add_subnode(t->tree,0,i?"direct-b":"direct-a");
		fdt32_t specs[]={cpu_to_fdt32(0x7f001010),cpu_to_fdt32(0x1700),0};
		fdt32_t regions[]={cpu_to_fdt32(0x7f001030),cpu_to_fdt32(0x7f001031)};
		if(node<0||fdt_setprop_u32(t->tree,node,"phandle",0x7f001020+i)||
			fdt_setprop(t->tree,node,"iommus",specs,sizeof(specs))||
			fdt_setprop(t->tree,node,"memory-region",regions,i?sizeof(regions):sizeof(regions[0])))return EIO;
	}
	node=fdt_add_subnode(t->tree,0,"iommu");
	if(node<0||fdt_setprop_u32(t->tree,node,"phandle",0x7f001010)||
		fdt_setprop_u32(t->tree,node,"#iommu-cells",2))return EIO;
	for(unsigned i=0;i<4;i++){
		map[5*i]=cpu_to_fdt32(0x100+8*i);
		map[5*i+1]=cpu_to_fdt32(0x7f001010);
		map[5*i+2]=cpu_to_fdt32(i==2?0x1500:0x1400+(masked&&i==1));
		map[5*i+3]=cpu_to_fdt32(i==3?0x1ff:masked&&!i?3:0);
		map[5*i+4]=cpu_to_fdt32(1);
	}
	node=fdt_add_subnode(t->tree,0,"host");
	if(node<0||fdt_setprop(t->tree,node,"iommu-map",map,sizeof(map)))return EIO;
	t->coherent_node=fdt_add_subnode(t->tree,node,"coherent");
	t->noncoherent_node=fdt_add_subnode(t->tree,node,"noncoherent");
	if(t->noncoherent_node<0)return EIO;
	if(fdt_setprop(t->tree,t->coherent_node,"iommu-map",map,sizeof(map))||
		fdt_setprop_u32(t->tree,t->coherent_node,"dma-coherent",1))
		return EIO;
	t->owner->of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/host")};
	t->smmu->of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/iommu")};
	t->direct_a=fdt_path_offset(t->tree,"/direct-a");
	t->direct_b=fdt_path_offset(t->tree,"/direct-b");
	return 0;
}

static int alias_direct_regions(alias_fixture*t){
	device*a=NULL,*b=NULL;
	bool registered_a=false,registered_b=false,conflict=false;
	int r=0;
	a=device_create_by_driver(&alias_driver),b=device_create_by_driver(&alias_driver);
	check(t,a&&b,"allocate direct-region aliases");
	a->of=(of_node){.fdt=&t->tree,.node=t->direct_a};
	b->of=t->smmu->of;
	a->dma_requester_valid=b->dma_requester_valid=true;
	a->dma_requester_id=0x200,b->dma_requester_id=0x201;
	snprintf(a->id,sizeof(a->id),"direct-a-%u",t==&fixtures[1]);
	snprintf(b->id,sizeof(b->id),"direct-b-%u",t==&fixtures[1]);
	check(t,!device_register(drv_system,a),"register first direct owner");registered_a=true;
	check(t,!device_register(drv_system,b),"register second direct owner");registered_b=true;
	check(t,!driver_call_probe(a)&&!driver_call_probe(b)&&!iommu_attach_device(a),
		"attach first direct-region owner");
	b->of.node=t->direct_b;
	for(unsigned kind=0;kind<2;kind++){
		check(t,!iommu_map_device(a,0x903000,kind?0x903000:0xa03000,PAGE_SIZE,
			kind?IOMMU_READ:IOMMU_READ|IOMMU_WRITE),"seed a conflicting direct page");
		conflict=true;
		check(t,iommu_attach_device(b)==EBUSY&&!iommu_device_is_attached(b)&&
			iommu_iova_to_phys_device(a,0x902000)==UINT64_MAX&&
			iommu_iova_to_phys_device(a,0x900000)==0x900000&&
			iommu_iova_to_phys_device(a,0x903000)==(kind?0x903000:0xa03000),
			"PA and permission conflicts unwind only the newly created direct pages");
		check(t,iommu_unmap_device(a,0x903000,PAGE_SIZE)==PAGE_SIZE,"remove direct conflict");
		conflict=false;
	}
	check(t,!iommu_map_device(a,0x902000,0x902000,2*PAGE_SIZE,
		IOMMU_READ|IOMMU_WRITE),"seed compatible direct pages");
	check(t,!iommu_attach_device(b),"attach to compatible existing pages");
	check(t,iommu_unmap_device(a,0x902000,2*PAGE_SIZE)==2*PAGE_SIZE,
		"release the original mapping owner");
	check(t,iommu_iova_to_phys_device(b,0x902000)==0x902000&&
		iommu_iova_to_phys_device(b,0x903000)==0x903000,
		"direct references retain compatible pages after original unmap");
	check(t,!iommu_detach_device(b)&&iommu_iova_to_phys_device(a,0x902000)==UINT64_MAX&&
		iommu_iova_to_phys_device(a,0x903000)==UINT64_MAX,
		"last direct owner releases compatible pages");
	t->fail_attach=b;
	check(t,iommu_attach_device(b)==EIO&&!iommu_device_is_attached(b)&&
		iommu_iova_to_phys_device(a,0x902000)==UINT64_MAX&&
		iommu_iova_to_phys_device(a,0x900000)==0x900000,
		"provider attach failure releases private pages and shared references");
	t->fail_attach=NULL;
	check(t,!iommu_attach_device(b)&&iommu_device_domain(a)==iommu_device_domain(b),
		"direct aliases share verified pages");
	check(t,!iommu_detach_device(b)&&iommu_iova_to_phys_device(a,0x902000)==UINT64_MAX&&
		iommu_iova_to_phys_device(a,0x900000)==0x900000,
		"detach retires the last private owner while a shared owner remains");
	check(t,!iommu_attach_device(b)&&!iommu_detach_device(a)&&
		iommu_iova_to_phys_device(b,0x900000)==0x900000,
		"reverse detach preserves the surviving direct-region owner");
out:
	t->fail_attach=NULL;
	if(conflict)iommu_unmap_device(a,0x903000,PAGE_SIZE);
	if(registered_b&&device_unregister(b))r=EIO;
	if(registered_a&&device_unregister(a))r=EIO;
	return r;
}

/* Exercise the shared coherent ledger; streaming maps reserve separate IOVAs. */
static dma_addr_t alias_shared_map(device*dev,void*cpu,size_t size,dma_direction dir){
	uintn_t physical=mm_virt_to_phys((uintn_t)cpu);
	dma_addr_t address;
	uint64_t mask=dev->dma_mask?dev->dma_mask:UINT64_MAX;
	int r=dma_iommu_map_range(dev,physical,size,mask,PAGE_SIZE,__func__,&address);

	(void)dir;
	if(r){SETERR(r);return UINT64_MAX;}
	return address;
}

static void alias_shared_unmap(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	(void)dir;
	dma_iommu_unmap_range(dev,dma,size);
}

static int alias_dma_share(alias_fixture *t, device *a, device *b,
			   bool reverse, bool same_buffer)
{
	void *cpu = NULL;
	uintn_t physical, page;
	dma_addr_t dma_a = UINT64_MAX, dma_b = UINT64_MAX;
	size_t offset_a = 0x40, offset_b = same_buffer ? 0x40 : 0x180;
	bool mapped_a = false, mapped_b = false;
	int r = 0;

	cpu = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	check(t, cpu, "allocate one physical page for alias DMA");
	physical = mm_virt_to_phys((uintn_t)cpu);
	page = round_down(physical, PAGE_SIZE);
	check(t, physical != UINTN_MAX, "translate alias DMA backing page");

	dma_a = alias_shared_map(a, (uint8_t *)cpu + offset_a, 128,
			       DMA_TO_DEVICE);
	check(t, dma_a != UINT64_MAX &&
		iommu_iova_to_phys_device(a, dma_a) == physical + offset_a,
		"map first alias DMA range");
	mapped_a = true;
	dma_b = alias_shared_map(b, (uint8_t *)cpu + offset_b, 128,
			       DMA_BIDIRECTIONAL);
	check(t, dma_b != UINT64_MAX &&
		iommu_iova_to_phys_device(b, dma_b) == physical + offset_b,
		"map second alias DMA range");
	mapped_b = true;
	check(t, iommu_iova_to_phys_device(a, dma_b + 17) ==
		page + offset_b + 17 &&
		iommu_iova_to_phys_device(b, dma_a + 17) ==
		page + offset_a + 17,
		"both aliases translate every live page owner");

	if (reverse) {
		alias_shared_unmap(b, dma_b, 128, DMA_BIDIRECTIONAL);
		mapped_b = false;
		check(t, dma_device_has_mappings(a) &&
			!dma_device_has_mappings(b) &&
			iommu_iova_to_phys_device(a, dma_a + 17) ==
			page + offset_a + 17,
			"reverse unmap preserves the first alias translation");
		alias_shared_unmap(a, dma_a, 128, DMA_TO_DEVICE);
		mapped_a = false;
	} else {
		alias_shared_unmap(a, dma_a, 128, DMA_TO_DEVICE);
		mapped_a = false;
		check(t, !dma_device_has_mappings(a) &&
			dma_device_has_mappings(b) &&
			iommu_iova_to_phys_device(b, dma_b + 17) ==
			page + offset_b + 17,
			"forward unmap preserves the second alias translation");
		alias_shared_unmap(b, dma_b, 128, DMA_BIDIRECTIONAL);
		mapped_b = false;
	}
	check(t, iommu_iova_to_phys_device(a, dma_a) == UINT64_MAX,
		"last alias unmap retires the shared translation");
out:
	if (mapped_a)
		alias_shared_unmap(a, dma_a, 128, DMA_TO_DEVICE);
	if (mapped_b)
		alias_shared_unmap(b, dma_b, 128, DMA_BIDIRECTIONAL);
	if (cpu)
		mm_mem_free(cpu);
	return r;
}

typedef struct alias_map_race{
	alias_fixture*fixture;
	device*dev;
	void*cpu;
	size_t offset;
	completion entered,resume;
	dma_addr_t dma;
	int map_result,detach_result;
	dma_addr_t initial_dma;
	dma_direction direction;
	bool paused;
	dma_iommu_batch*reservation;
	uint64_t reserved;
	dma_iommu_test_event pause_event;
	completion detach_done;
}alias_map_race;

static void alias_map_pause(device*dev,dma_iommu_test_event event,void*data){
	alias_map_race*race=data;
	if(event!=race->pause_event||dev!=race->dev||race->paused)return;
	race->paused=true;
	complete_all(&race->entered);
	(void)wait_for_completion_timeout(&race->resume,2000);
}

static int alias_map_worker(void*data){
	alias_map_race*race=data;
	race->dma=alias_shared_map(race->dev,(uint8_t*)race->cpu+race->offset,
		128,race->direction);
	race->map_result=race->dma==UINT64_MAX?(errno?:EIO):0;
	return 0;
}

static int alias_detach_worker(void*data){
	alias_map_race*race=data;
	race->detach_result=iommu_detach_device(race->dev);
	complete_all(&race->detach_done);
	return 0;
}

static int alias_detach_during_map(alias_fixture*t,device*a,device*b){
	alias_map_race race={.fixture=t,.dev=b,.offset=0x180};
	dma_addr_t dma_a=UINT64_MAX;
	task*mapper=NULL,*detacher=NULL;
	uintn_t physical,page;
	bool mapped_a=false;
	int r=0,status;

	race.cpu=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	check(t,race.cpu,"allocate DMA page for detach race");
	physical=mm_virt_to_phys((uintn_t)race.cpu);
	page=round_down(physical,PAGE_SIZE);
	check(t,physical!=UINTN_MAX,"translate detach race DMA page");
	dma_a=alias_shared_map(a,(uint8_t*)race.cpu+0x40,128,DMA_TO_DEVICE);
	check(t,dma_a!=UINT64_MAX&&iommu_iova_to_phys_device(a,dma_a)==physical+0x40,
		"map live peer before detach race");
	mapped_a=true;
	completion_init(&race.entered,"alias-map-entered");
	completion_init(&race.resume,"alias-map-resume");
	completion_init(&race.detach_done,"alias-detach-done");
	dma_iommu_test_set_hook(alias_map_pause,&race);
	mapper=task_create_kernel_ex("alias-map-paused",alias_map_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	check(t,mapper,"create paused alias mapper");
	check(t,!task_start(mapper),"start paused alias mapper");
	check(t,!wait_for_completion_timeout(&race.entered,2000),
		"pause alias map after its domain pin");
	detacher=task_create_kernel_ex("alias-detach-drain",alias_detach_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	check(t,detacher,"create alias detach worker");
	check(t,!task_start(detacher),"start alias detach worker");
	check(t,wait_for_completion_timeout(&race.detach_done,50)==ETIMEDOUT,
		"detach remains blocked while the mapper holds its pin");
	complete_all(&race.resume);
	check(t,!task_join(mapper,&status)&&!status,"join paused alias mapper");
	mapper=NULL;
	check(t,!task_join(detacher,&status)&&!status,"join alias detach worker");
	detacher=NULL;
	check(t,!race.map_result&&race.detach_result==EBUSY&&
		iommu_device_domain(b)==iommu_device_domain(a)&&
		dma_device_has_mappings(a)&&dma_device_has_mappings(b)&&
		iommu_iova_to_phys_device(a,race.dma+17)==page+0x180+17,
		"detach waits for an in-flight peer publication");
	alias_shared_unmap(b,race.dma,128,DMA_BIDIRECTIONAL);
	race.map_result=EIO;
	race.dma=UINT64_MAX;
	alias_shared_unmap(a,dma_a,128,DMA_TO_DEVICE);
	mapped_a=false;
out:
	dma_iommu_test_set_hook(NULL,NULL);
	complete_all(&race.resume);
	if(mapper)(void)task_join(mapper,NULL);
	if(detacher)(void)task_join(detacher,NULL);
	if(race.map_result==0&&race.dma!=UINT64_MAX)
		alias_shared_unmap(b,race.dma,128,DMA_BIDIRECTIONAL);
	if(mapped_a)alias_shared_unmap(a,dma_a,128,DMA_TO_DEVICE);
	if(race.cpu)mm_mem_free(race.cpu);
	return r;
}

static int alias_unreserve_worker(void*data){
	alias_map_race*race=data;

	dma_iommu_unreserve(race->reservation);
	race->reservation=NULL;
	return 0;
}

static int alias_reservation_remap_detach(alias_fixture*t,device*a){
	alias_map_race race={.fixture=t,.dma=UINT64_MAX,
		.pause_event=DMA_IOMMU_TEST_RESERVATION_UNLINKED};
	task*releaser=NULL,*detacher=NULL;
	device*b=NULL;
	uintn_t physical;
	bool live=false,registered=false,attached=false;
	uint64_t started;
	int r=0,status;

	completion_init(&race.entered,"reservation-unlinked");
	completion_init(&race.resume,"reservation-release-pin");
	completion_init(&race.detach_done,"reservation-detach-done");
	b=device_create_by_driver(&alias_driver);
	check(t,b,"allocate coherent reservation peer");
	b->of=(of_node){.fdt=&t->tree,.node=t->coherent_node};
	b->dma_requester_id=0x100;
	b->dma_requester_valid=true;
	snprintf(b->id,sizeof(b->id),"pci-alias-reserve-peer-%u",t==&fixtures[1]);
	check(t,!device_register(drv_system,b),"register coherent reservation peer");
	registered=true;
	check(t,!driver_call_probe(b)&&!iommu_attach_device(b),"attach reservation peer");
	attached=true;
	race.dev=b;
	race.cpu=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	check(t,race.cpu,"allocate reservation-ordering DMA page");
	physical=mm_virt_to_phys((uintn_t)race.cpu);
	check(t,physical!=UINTN_MAX,"translate reservation-ordering DMA page");
	t->remap_calls=0,t->remap_live=true,t->remap_fail=false;
	race.initial_dma=alias_shared_map(a,race.cpu,128,DMA_TO_DEVICE);
	check(t,race.initial_dma!=UINT64_MAX&&
		iommu_iova_to_phys_device(a,race.initial_dma)==physical,
		"publish a live shared translation before reservation ordering");
	live=true;
	check(t,!dma_iommu_reserve(b,UINT32_MAX,PAGE_SIZE,PAGE_SIZE,0,PAGE_SIZE,
				   &race.reservation,&race.reserved),
		"publish an IOVA reservation before the shared map");
	check(t,iommu_detach_device(b)==EBUSY,
		"a published reservation rejects detach");
	t->remap_fail=true;
	race.dma=alias_shared_map(b,race.cpu,128,DMA_BIDIRECTIONAL);
	check(t,race.dma==UINT64_MAX&&errno==EIO&&t->remap_calls==1&&t->remap_live,
		"failed shared remap preserves the live peer and reservation");
	t->remap_fail=false;
	check(t,dma_device_has_mappings(b)&&iommu_detach_device(b)==EBUSY,
		"failed map rollback leaves the independent reservation published");
	check(t,iommu_iova_to_phys_device(a,race.reserved)==UINT64_MAX,
		"failed remap cannot publish over the reserved interval");
	dma_iommu_test_set_hook(alias_map_pause,&race);
	releaser=task_create_kernel_ex("reservation-release-paused",alias_unreserve_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	check(t,releaser,"create reservation release worker");
	check(t,!task_start(releaser),"start reservation release worker");
	check(t,!wait_for_completion_timeout(&race.entered,2000)&&!dma_device_has_mappings(b),
		"pause after unpublishing the reservation with its pin still held");
	detacher=task_create_kernel_ex("reservation-detach-drain",alias_detach_worker,&race,
		TASK_PRIORITY_DEFAULT,false);
	check(t,detacher,"create reservation detacher");
	check(t,!task_start(detacher),"start reservation detacher");
	started=timer_read_milliseconds();
	while(iommu_device_domain(b)&&timer_read_milliseconds()-started<2000)
		task_msleep(1);
	check(t,!iommu_device_domain(b),"detach unpublishes the attachment before draining");
	check(t,wait_for_completion_timeout(&race.detach_done,50)==ETIMEDOUT,
		"detach drains the pin after the last reservation page disappears");
	complete_all(&race.resume);
	check(t,!task_join(releaser,&status)&&!status,"join reservation release worker");
	releaser=NULL;
	check(t,!task_join(detacher,&status)&&!status,
		"detach completes only after reservation release");
	detacher=NULL;
	attached=false;
	check(t,race.detach_result==0,"detach succeeds after reservation release");
	check(t,iommu_iova_to_phys_device(a,race.initial_dma)==physical,
		"peer translation survives failed remap and reservation detach");
	alias_shared_unmap(a,race.initial_dma,128,DMA_TO_DEVICE);
	live=false;
out:
	t->remap_fail=false;
	dma_iommu_test_set_hook(NULL,NULL);
	complete_all(&race.resume);
	if(releaser)(void)task_join(releaser,NULL);
	if(detacher)(void)task_join(detacher,NULL);
	dma_iommu_unreserve(race.reservation);
	if(race.dma!=UINT64_MAX)alias_shared_unmap(b,race.dma,128,DMA_BIDIRECTIONAL);
	if(live)alias_shared_unmap(a,race.initial_dma,128,DMA_TO_DEVICE);
	if(attached&&iommu_detach_device(b))r=EIO;
	if(registered&&device_unregister(b))r=EIO;
	if(race.cpu)mm_mem_free(race.cpu);
	return r;
}

static int alias_dma_remap(alias_fixture*t,device*a){
	device*b=NULL;
	void*cpu=NULL;
	uintn_t physical,page;
	dma_addr_t dma_a=UINT64_MAX,dma_b=UINT64_MAX;
	bool mapped_a=false,mapped_b=false,attached_b=false,registered_b=false;
	int r=0;

	b=device_create_by_driver(&alias_driver);
	check(t,b,"allocate coherent remap peer");
	b->of=(of_node){.fdt=&t->tree,.node=t->coherent_node};
	b->dma_requester_id=0x100;
	b->dma_requester_valid=true;
	snprintf(b->id,sizeof(b->id),"pci-alias-remap-peer-%u",t==&fixtures[1]);
	check(t,!device_register(drv_system,b),"register coherent remap peer");
	registered_b=true;
	check(t,!driver_call_probe(b)&&!iommu_attach_device(b),"attach coherent remap peer");
	attached_b=true;
	check(t,iommu_device_domain(a)==iommu_device_domain(b),
		"remap peer shares the alias stream domain");
	cpu=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	check(t,cpu,"allocate one page for attribute remap");
	physical=mm_virt_to_phys((uintn_t)cpu);
	page=round_down(physical,PAGE_SIZE);
	check(t,physical!=UINTN_MAX,"translate attribute remap page");
	t->remap_calls=0,t->remap_live=true,t->remap_fail=false;
	dma_a=alias_shared_map(a,(uint8_t*)cpu+0x40,128,DMA_TO_DEVICE);
	check(t,dma_a!=UINT64_MAX&&iommu_iova_to_phys_device(a,dma_a)==physical+0x40,
		"map noncoherent first peer");
	mapped_a=true;
	t->remap_fail=true;
	dma_b=alias_shared_map(b,(uint8_t*)cpu+0x180,128,DMA_BIDIRECTIONAL);
	check(t,dma_b==UINT64_MAX&&!dma_device_has_mappings(b)&&
		t->remap_calls==1&&t->remap_live&&
		iommu_iova_to_phys_device(a,dma_a+17)==page+0x40+17,
		"failed union remap preserves the live translation");
	t->remap_fail=false;
	dma_b=alias_shared_map(b,(uint8_t*)cpu+0x180,128,DMA_BIDIRECTIONAL);
	check(t,dma_b!=UINT64_MAX&&iommu_iova_to_phys_device(b,dma_b)==physical+0x180&&
		t->remap_calls==2&&t->remap_live&&
		iommu_iova_to_phys_device(a,dma_a+17)==page+0x40+17,
		"cached peer joins without removing the live translation");
	mapped_b=true;
	alias_shared_unmap(b,dma_b,128,DMA_BIDIRECTIONAL);
	mapped_b=false;
	check(t,t->remap_calls==3&&t->remap_live&&
		iommu_iova_to_phys_device(a,dma_a+17)==page+0x40+17,
		"cached peer leaves without removing the live translation");
	alias_shared_unmap(a,dma_a,128,DMA_TO_DEVICE);
	mapped_a=false;
out:
	t->remap_fail=false;
	if(mapped_b)alias_shared_unmap(b,dma_b,128,DMA_BIDIRECTIONAL);
	if(mapped_a)alias_shared_unmap(a,dma_a,128,DMA_TO_DEVICE);
	if(attached_b&&iommu_detach_device(b))r=EIO;
	if(registered_b&&device_unregister(b))r=EIO;
	if(cpu)mm_mem_free(cpu);
	return r;
}

static int alias_remap_recovery(alias_fixture*t,device*a){
	const iommu_domain*core=iommu_device_domain(a);
	arm_smmu_domain*domain=core->private;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	bool mapped=false,extra=false;
	int r=0;
	for(unsigned kind=0;kind<2;kind++){
		check(t,!iommu_map_device(a,0xb00000,0xc00000,PAGE_SIZE,prot),"seed real remap failure page");
		mapped=true;
		domain->test_remap_sync_failures=kind?1:2;
		domain->test_remap_rollback_failures=kind?2:0;
		check(t,iommu_remap_device(a,0xb00000,0xc00000,PAGE_SIZE,prot,prot|IOMMU_CACHE)==EIO&&
			domain->remap_pending&&domain->remap_restored==!kind&&
			smmu_ops.mapping_matches((iommu_domain*)core,0xb00000,0xc00000,PAGE_SIZE,
				kind?prot|IOMMU_CACHE:prot)==0,
			"real remap retains failed double-sync or rollback transaction");
		if(!kind)domain->test_remap_sync_failures=1;
		check(t,iommu_map_device(a,0xb01000,0xc01000,PAGE_SIZE,prot)==EBUSY&&
			domain->remap_pending&&iommu_iova_to_phys_device(a,0xb01000)==UINT64_MAX,
			"pending remap blocks new mappings while recovery still fails");
		domain->test_remap_sync_failures=1;
		check(t,!iommu_unmap_device(a,0xb00000,PAGE_SIZE)&&domain->remap_pending,
			"pending remap blocks unmap until the old permissions are synchronized");
		domain->test_remap_sync_failures=1;
		check(t,iommu_detach_device(a)==EBUSY&&domain->remap_pending&&iommu_device_domain(a)==core,
			"pending remap prevents detach from discarding its transaction");
		domain->test_remap_sync_failures=domain->test_remap_rollback_failures=0;
		check(t,!iommu_map_device(a,0xb01000,0xc01000,PAGE_SIZE,prot),
			"a later operation recovers the old PTE and completes its TLB sync");
		extra=true;
		check(t,!domain->remap_pending&&
			smmu_ops.mapping_matches((iommu_domain*)core,0xb00000,0xc00000,PAGE_SIZE,prot)==0&&
			iommu_iova_to_phys_device(a,0xb00000)==0xc00000,
			"recovery restores the ledger's old permissions without a translation hole");
		check(t,iommu_unmap_device(a,0xb01000,PAGE_SIZE)==PAGE_SIZE,"retire post-recovery mapping");
		extra=false;
		check(t,iommu_unmap_device(a,0xb00000,PAGE_SIZE)==PAGE_SIZE,"retire recovered mapping");
		mapped=false;
	}
out:
	domain->test_remap_sync_failures=domain->test_remap_rollback_failures=0;
	if(extra)iommu_unmap_device(a,0xb01000,PAGE_SIZE);
	if(mapped)iommu_unmap_device(a,0xb00000,PAGE_SIZE);
	return r;
}

typedef struct pending_ledger_state{
	device *owner,*peer;
	arm_smmu_domain *domain;
	void *cpu;
	dma_addr_t address;
	int result;
}pending_ledger_state;

static int pending_ledger_worker(void *data){
	pending_ledger_state*state=data;
	state->address=alias_shared_map(state->owner,state->cpu,128,DMA_TO_DEVICE);
	state->result=state->address==UINT64_MAX?errno:0;
	return 0;
}

static int alias_pending_ledger(alias_fixture*t,device*a,device*b){
	pending_ledger_state state={.owner=a,.peer=b,.domain=iommu_device_domain(a)->private};
	task*worker=NULL;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int status,r=0;
	t->owner=a;
	state.cpu=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE);
	check(t,state.cpu,"allocate pending ledger page");
	check(t,!iommu_map_device(b,0xb00000,0xc00000,PAGE_SIZE,prot),
		"seed pending remap recovery page");
	state.domain->test_remap_sync_failures=1;
	state.domain->test_remap_rollback_failures=2;
	check(t,iommu_remap_device(b,0xb00000,0xc00000,PAGE_SIZE,prot,prot|IOMMU_CACHE)==EIO&&
		state.domain->remap_pending,"leave a failed provider remap pending");
	t->race_entered=t->race_release=false;
	dma_iommu_test_set_hook(alias_test_notify,t);
	worker=task_create_kernel_ex("alias-pending-ledger",pending_ledger_worker,&state,
		TASK_PRIORITY_DEFAULT,false);
	check(t,worker,"start pending ledger worker");
	check(t,!task_start(worker),"run pending ledger worker");
	for(unsigned int attempt=0;attempt<2000&&!t->race_entered;attempt++)
		task_msleep(1);
	check(t,t->race_entered,"pause the worker after acquiring its domain pin");
	t->race_release=true;
	check(t,!task_join(worker,&status)&&!status,"finish pending ledger worker");
	check(t,state.result&&state.address==UINT64_MAX,"pending recovery rejects the ledger reference");
	state.domain->test_remap_sync_failures=state.domain->test_remap_rollback_failures=0;
	check(t,!iommu_map_device(a,0xb02000,0xc02000,PAGE_SIZE,prot),
		"a later map recovers the failed remap after the ledger rejection");
	check(t,iommu_unmap_device(a,0xb02000,PAGE_SIZE)==PAGE_SIZE,"retire post-recovery mapping");
	check(t,!state.domain->remap_pending&&smmu_ops.mapping_matches(
		(iommu_domain*)state.domain,0xb00000,0xc00000,PAGE_SIZE,prot)==0,
		"recovery restores the ledger's old permissions without a translation hole");
	worker=NULL;
out:
	t->race_release=true;
	if(worker)task_join(worker,&status);
	dma_iommu_test_set_hook(NULL,NULL);
	if(state.cpu)mm_mem_free(state.cpu);
	return r;
}

typedef struct ownership_race_state{
	device*dev;
	uint64_t iova,physical;
	size_t size;
	int result;
}ownership_race_state;

static int ownership_map_worker(void*data){
	ownership_race_state*state=data;
	state->result=iommu_map_device(state->dev,state->iova,state->physical,
		state->size,IOMMU_READ|IOMMU_WRITE);
	return 0;
}

static int ownership_unmap_worker(void*data){
	ownership_race_state*state=data;
	state->result=(int)iommu_unmap_device(state->dev,state->iova,state->size);
	return 0;
}

static void ownership_race_notify(iommu_ownership_test_event event,void*data){
	alias_fixture*t=data;
	if(!t||event!=IOMMU_OWNERSHIP_TEST_MAP_MAPPED)return;
	t->race_entered=true;
	while(!t->race_release)task_msleep(1);
}

static int alias_noop_unmap_fence(alias_fixture*t,device*a){
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int r=0;
	check(t,iommu_unmap_device(a,0xb20000,PAGE_SIZE)==0,
		"an untracked absent unmap retires nothing");
	check(t,!iommu_map_device(a,0xb20000,0xc20000,PAGE_SIZE,prot),
		"map still succeeds after an untracked no-op unmap");
	check(t,iommu_unmap_device(a,0xb20000,PAGE_SIZE)==PAGE_SIZE,
		"retire the post-no-op mapping");
out:
	if(iommu_device_is_attached(a))iommu_unmap_device(a,0xb20000,PAGE_SIZE);
	return r;
}

/* A few screens' worth of pages: a lookup among them must not pass more than a handful. */
static int alias_many_pages(alias_fixture*t,device*a){
	const uint64_t iova=0x10000000,physical=0x40000000;
	const size_t size=8192U*PAGE_SIZE,hole=16U*PAGE_SIZE;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	iommu_attachment**attachments=NULL;
	size_t count=0,before;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(a,&attachments,&count)&&count==1,
		"snapshot the attachment of many pages");
	iommu_group*group=attachments[0]->group;
	before=group->page_count;
	check(t,!iommu_map_device(a,iova,physical,size,prot)&&group->page_count==before+8192U,
		"map and record many pages");
	/* without memory for a larger table the first one stays */
	if(group->table)check(t,iommu_owned_test_longest(group)<=4U,"many pages leave a lookup short");
	else log_warn("no larger table for many pages: their lookups are not checked");
	check(t,iommu_map_device(a,iova+size/2U,physical,PAGE_SIZE,prot)==EEXIST,
		"a page among many is still found taken");
	check(t,iommu_unmap_device(a,iova+size/2U,hole)==hole&&
		iommu_iova_to_phys_device(a,iova+size/2U-PAGE_SIZE)==physical+size/2U-PAGE_SIZE&&
		iommu_iova_to_phys_device(a,iova+size/2U+hole)==physical+size/2U+hole,
		"a hole among many leaves its neighbours mapped");
	check(t,!iommu_map_device(a,iova+size/2U,physical+size/2U,hole,prot),"fill the hole again");
	check(t,iommu_unmap_device(a,iova,size)==size&&group->page_count==before,
		"retire many pages and their records");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(iommu_device_is_attached(a))iommu_unmap_device(a,iova,size);
	return r;
}

static int alias_multirun_retire_retry(alias_fixture*t,device*a){
	const iommu_domain*domain=iommu_device_domain(a);
	arm_smmu_domain*smmu=domain->private;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int r=0;
	check(t,!iommu_map_device(a,0xb30000,0xc30000,PAGE_SIZE,prot),
		"seed the first tracked run page");
	check(t,!iommu_map_device(a,0xb31000,0xc31000,PAGE_SIZE,prot),
		"seed the tracked middle page");
	check(t,!iommu_map_device(a,0xb32000,0xc32000,PAGE_SIZE,prot),
		"seed the last tracked run page");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_unmap_device(a,0xb30000,3*PAGE_SIZE)==0,
		"the first run's TLB failure retires nothing");
	smmu->test_unmap_sync_failures=0;
	check(t,iommu_unmap_device(a,0xb30000,3*PAGE_SIZE)==3*PAGE_SIZE,
		"retrying the original request completes every run");
out:
	if(iommu_device_is_attached(a)){
		((arm_smmu_domain*)iommu_device_domain(a)->private)->test_unmap_sync_failures=0;
		iommu_unmap_device(a,0xb30000,3*PAGE_SIZE);
	}
	return r;
}

static int alias_midfence_retire_retry(alias_fixture*t,device*a,device*b){
	const iommu_domain*domain=iommu_device_domain(a);
	arm_smmu_domain*smmu=domain->private;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	iommu_attachment**attachments=NULL;
	size_t count=0;
	int r=0;
	check(t,!iommu_map_device(a,0xb50000,0xc50000,PAGE_SIZE,prot),
		"seed the shared first-run page");
	check(t,!iommu_attachment_snapshot_get(b,&attachments,&count)&&count==1,
		"snapshot the peer attachment");
	check(t,!iommu_owned_get(attachments[0],0xb50000,0xc50000),
		"the peer borrows a reference on the first page");
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_map_device(a,0xb51000,0xc51000,PAGE_SIZE,prot),
		"seed the second-run page");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_unmap_device(a,0xb50000,2*PAGE_SIZE)==PAGE_SIZE,
		"the first run only drops a ref; the second run fences mid-request");
	smmu->test_unmap_sync_failures=0;
	check(t,iommu_unmap_device(a,0xb50000,2*PAGE_SIZE)==2*PAGE_SIZE,
		"retrying the original request recovers a mid-request fence");
	check(t,iommu_unmap_device(b,0xb50000,PAGE_SIZE)==PAGE_SIZE,
		"the peer retires its borrowed reference");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(iommu_device_is_attached(a)){
		((arm_smmu_domain*)iommu_device_domain(a)->private)->test_unmap_sync_failures=0;
		iommu_unmap_device(a,0xb50000,2*PAGE_SIZE);
	}
	if(iommu_device_is_attached(b))iommu_unmap_device(b,0xb50000,PAGE_SIZE);
	return r;
}

static int alias_map_retire_race(alias_fixture*t,device*a,device*b){
	arm_smmu_domain*domain=iommu_device_domain(a)->private;
	ownership_race_state map_state={.dev=a,.iova=0xb10000,.physical=0xc10000,.size=PAGE_SIZE};
	ownership_race_state unmap_state={.dev=b,.iova=0xb11000,.physical=0xc11000,.size=PAGE_SIZE};
	task*map_task=NULL,*unmap_task=NULL;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int status,r=0;
	uint64_t translated;
	check(t,!iommu_map_device(b,0xb11000,0xc11000,PAGE_SIZE,prot),
		"seed the retire-fence victim mapping");
	t->race_entered=t->race_release=false;
	iommu_ownership_test_set_hook(ownership_race_notify,t);
	map_task=task_create_kernel_ex("alias-map-race",ownership_map_worker,&map_state,
		TASK_PRIORITY_DEFAULT,false);
	check(t,map_task,"start the racing map worker");
	check(t,!task_start(map_task),"run the racing map worker");
	for(unsigned attempt=0;attempt<2000&&!t->race_entered;attempt++)task_msleep(1);
	check(t,t->race_entered,"pause the map after its provider PTE is live");
	domain->test_unmap_sync_failures=1;
	unmap_task=task_create_kernel_ex("alias-unmap-race",ownership_unmap_worker,&unmap_state,
		TASK_PRIORITY_DEFAULT,false);
	check(t,unmap_task,"start the racing unmap worker");
	check(t,!task_start(unmap_task),"run the racing unmap worker");
	task_msleep(20);
	t->race_release=true;
	check(t,!task_join(map_task,&status)&&!status,"finish the racing map worker");
	map_task=NULL;
	check(t,!task_join(unmap_task,&status)&&!status,"finish the racing unmap worker");
	unmap_task=NULL;
	iommu_ownership_test_set_hook(NULL,NULL);
	domain->test_unmap_sync_failures=0;
	translated=iommu_iova_to_phys_device(a,0xb10000);
	check(t,iommu_unmap_device(b,0xb11000,PAGE_SIZE)==PAGE_SIZE,
		"the victim retire fence recovers on retry");
	if(!map_state.result){
		check(t,translated==0xc10000,"a committed race map keeps its translation");
		check(t,iommu_unmap_device(a,0xb10000,PAGE_SIZE)==PAGE_SIZE,
			"the committed race map stays tracked and reclaimable");
	}else{
		check(t,translated==UINT64_MAX,"a failed race map leaves no stale translation");
	}
out:
	t->race_release=true;
	iommu_ownership_test_set_hook(NULL,NULL);
	if(domain)domain->test_unmap_sync_failures=0;
	if(map_task)task_join(map_task,&status);
	if(unmap_task)task_join(unmap_task,&status);
	if(iommu_device_is_attached(a))iommu_unmap_device(a,0xb10000,PAGE_SIZE);
	if(iommu_device_is_attached(b))iommu_unmap_device(b,0xb11000,PAGE_SIZE);
	return r;
}

static int alias_detach_untracked_pending(alias_fixture*t,device*c){
	const iommu_domain*domain=iommu_device_domain(c);
	arm_smmu_domain*smmu=domain->private;
	iommu_attachment**attachments=NULL;
	iommu_attachment*attachment=NULL;
	size_t count=0;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int r=0;
	check(t,!domain->provider->ops->map((iommu_domain*)domain,0xb40000,0xc40000,
		PAGE_SIZE,prot|IOMMU_PAGE_ONLY),"seed an untracked external PTE");
	check(t,!iommu_attachment_snapshot_get(c,&attachments,&count)&&count==1,
		"snapshot the external mapping owner");
	attachment=attachments[0];
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_owned_unmap(attachment,0xb40000,PAGE_SIZE,true)==0,
		"an internal untracked unmap retains its failed TLB transaction");
	smmu->test_unmap_sync_failures=0;
	check(t,smmu->unmap_done!=0,"the provider keeps the pending unmap");
	check(t,!iommu_detach_device(c),"detach recovers the untracked pending transaction");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(iommu_device_is_attached(c)){
		((arm_smmu_domain*)iommu_device_domain(c)->private)->test_unmap_sync_failures=0;
		if(attachment)(void)iommu_owned_unmap(attachment,0xb40000,PAGE_SIZE,true);
		(void)iommu_detach_device(c);
	}
	return r;
}

/* A direct-region unmap whose TLB sync fails fences the group; retrying the
 * direct release must recover the fence and free the page without reading the
 * freed page through a lingering direct ref (page lifetime, MF2 2a). */
static int alias_direct_fence_retry_detach(alias_fixture*t,device*c){
	const iommu_domain*domain=iommu_device_domain(c);
	arm_smmu_domain*smmu=domain->private;
	iommu_attachment**attachments=NULL;
	iommu_attachment*attachment=NULL;
	iommu_group*group=NULL;
	size_t count=0;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(c,&attachments,&count)&&count==1,
		"snapshot the isolated direct owner");
	attachment=attachments[0];
	group=attachment->group;
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_owned_direct_get(attachment,0xb60000,0xc60000)&&
		iommu_iova_to_phys_device(c,0xb60000)==0xc60000,
		"seed a private direct-region page");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_owned_direct_put(attachment)==EIO&&smmu->unmap_done&&
		!iommu_owned_empty(group)&&iommu_device_is_attached(c),
		"a failed direct TLB sync fences the group and keeps the page");
	smmu->test_unmap_sync_failures=0;
	check(t,!iommu_owned_direct_put(attachment),
		"retrying the direct release recovers the fence without a page UAF");
	check(t,iommu_owned_empty(group)&&
		iommu_iova_to_phys_device(c,0xb60000)==UINT64_MAX,
		"the recovered direct fence leaves the group empty");
	check(t,!iommu_detach_device(c),"detach completes after direct fence recovery");
	check(t,!pci_iommu_attach_device(t->endpoints[2])&&iommu_device_is_attached(c),
		"the isolated group is reusable after a clean direct release");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(iommu_device_is_attached(c))
		((arm_smmu_domain*)iommu_device_domain(c)->private)->test_unmap_sync_failures=0;
	return r;
}

static int alias_direct_range_flush(alias_fixture*t,device*c){
	iommu_attachment**attachments=NULL;
	iommu_attachment*attachment=NULL;
	size_t count=0;
	unsigned prot=IOMMU_READ|IOMMU_WRITE,flushes;
	bool conflict=false;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(c,&attachments,&count)&&count==1,
		"snapshot the direct range owner");
	attachment=attachments[0];
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	flushes=t->flushes;
	check(t,!iommu_owned_direct_get_range(attachment,0xbc0000,0xcc0000,4*PAGE_SIZE)&&
		t->flushes==flushes+1&&
		iommu_iova_to_phys_device(c,0xbc3000)==0xcc3000,
		"a direct region is invalidated once");
	check(t,!iommu_owned_direct_get_range(attachment,0xbc0000,0xcc0000,4*PAGE_SIZE)&&
		t->flushes==flushes+1,
		"taking references on mapped pages needs no invalidation");
	check(t,!iommu_map_device(c,0xbd2000,0xce0000,PAGE_SIZE,prot),
		"seed a conflict in the middle of a direct region");
	conflict=true;
	flushes=t->flushes;
	check(t,iommu_owned_direct_get_range(attachment,0xbd0000,0xcd0000,4*PAGE_SIZE)==EBUSY&&
		t->flushes==flushes+1&&
		iommu_iova_to_phys_device(c,0xbd1000)==0xcd1000&&
		iommu_iova_to_phys_device(c,0xbd3000)==UINT64_MAX,
		"a partial direct region is invalidated before the failure returns");
	check(t,!iommu_owned_direct_put(attachment)&&
		iommu_iova_to_phys_device(c,0xbd0000)==UINT64_MAX&&
		iommu_iova_to_phys_device(c,0xbd1000)==UINT64_MAX&&
		iommu_iova_to_phys_device(c,0xbd2000)==0xce0000&&
		iommu_iova_to_phys_device(c,0xbc0000)==UINT64_MAX,
		"rollback retires only the direct pages");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(attachment)(void)iommu_owned_direct_put(attachment);
	if(conflict)iommu_unmap_device(c,0xbd2000,PAGE_SIZE);
	return r;
}

static int alias_own_normal_fence_with_direct_refs_detaches(alias_fixture*t,device*c){
	const iommu_domain*domain=iommu_device_domain(c);
	arm_smmu_domain*smmu=domain->private;
	iommu_attachment**attachments=NULL;
	iommu_attachment*attachment=NULL;
	size_t count=0;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(c,&attachments,&count)&&count==1,
		"snapshot the isolated direct and normal owner");
	attachment=attachments[0];
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_owned_direct_get(attachment,0xb90000,0xc90000)&&
		iommu_iova_to_phys_device(c,0xb90000)==0xc90000,
		"seed a direct region on the isolated owner");
	check(t,!iommu_map_device(c,0xba0000,0xca0000,PAGE_SIZE,prot)&&
		iommu_iova_to_phys_device(c,0xba0000)==0xca0000,
		"seed a normal mapping on the same owner");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_unmap_device(c,0xba0000,PAGE_SIZE)==0&&smmu->unmap_done,
		"the owner's failed normal unmap fences the group");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_detach_device(c)==EIO&&iommu_device_is_attached(c)&&
		iommu_iova_to_phys_device(c,0xb90000)==0xc90000,
		"detach keeps the direct ref while normal recovery still fails");
	smmu->test_unmap_sync_failures=0;
	check(t,!iommu_detach_device(c)&&!iommu_device_is_attached(c),
		"detach recovers the own normal fence before dropping direct refs");
	check(t,!pci_iommu_attach_device(t->endpoints[2])&&iommu_device_is_attached(c),
		"the isolated group is reusable after own-normal fence recovery");
	check(t,iommu_iova_to_phys_device(c,0xb90000)==UINT64_MAX&&
		iommu_iova_to_phys_device(c,0xba0000)==UINT64_MAX,
		"reattach sees both translations and the ownership ledger cleared");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	if(iommu_device_is_attached(c)){
		smmu->test_unmap_sync_failures=0;
		iommu_unmap_device(c,0xba0000,PAGE_SIZE);
		iommu_detach_device(c);
	}
	if(!iommu_device_is_attached(c))pci_iommu_attach_device(t->endpoints[2]);
	return r;
}

/* A normal unmap fence belongs to its origin attachment: a foreign alias's
 * detach must wait (EBUSY) instead of retiring a ledger it does not own, and
 * only the origin's retry may empty the group (stale ownership, MF2 2b). */
static int alias_foreign_normal_fence_blocks_detach(alias_fixture*t,device*a,device*b){
	const iommu_domain*domain=iommu_device_domain(b);
	arm_smmu_domain*smmu=domain->private;
	iommu_attachment**attachments=NULL;
	size_t count=0;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	bool a_detached=false;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(b,&attachments,&count)&&count==1,
		"snapshot the fence origin attachment");
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_map_device(b,0xb70000,0xc70000,PAGE_SIZE,prot),
		"seed a normal mapping owned by the peer");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_unmap_device(b,0xb70000,PAGE_SIZE)==0&&smmu->unmap_done,
		"the peer's failed normal unmap fences the shared group");
	smmu->test_unmap_sync_failures=0;
	check(t,iommu_detach_device(a)==EBUSY&&iommu_device_is_attached(a)&&
		smmu->unmap_done,
		"a foreign detach cannot retire another attachment's fence");
	check(t,iommu_unmap_device(b,0xb70000,PAGE_SIZE)==PAGE_SIZE&&!smmu->unmap_done&&
		iommu_iova_to_phys_device(b,0xb70000)==UINT64_MAX,
		"the origin retries its own unmap and retires the fenced page");
	check(t,!iommu_detach_device(a),"the foreign detach completes once the fence is gone");
	a_detached=true;
	check(t,!pci_iommu_attach_device(t->endpoints[0])&&iommu_device_is_attached(a),
		"the foreign alias rejoins its shared domain");
	a_detached=false;
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	smmu->test_unmap_sync_failures=0;
	if(a_detached)pci_iommu_attach_device(t->endpoints[0]);
	if(iommu_device_is_attached(b))iommu_unmap_device(b,0xb70000,PAGE_SIZE);
	return r;
}

static int alias_foreign_unmap_fence(alias_fixture*t,device*a,device*b){
	const iommu_domain*domain=iommu_device_domain(b);
	arm_smmu_domain*smmu=domain->private;
	unsigned prot=IOMMU_READ|IOMMU_WRITE;
	bool mapped_a=false,mapped_b=false;
	int r=0;
	check(t,!iommu_map_device(b,0xb70000,0xc70000,PAGE_SIZE,prot),
		"seed the retained fence page");
	mapped_b=true;
	check(t,!iommu_map_device(a,0xb71000,0xc71000,PAGE_SIZE,prot),
		"seed the adjacent foreign page");
	mapped_a=true;
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_unmap_device(b,0xb70000,2*PAGE_SIZE)==0&&smmu->unmap_done,
		"the origin fences its multi-page unmap");
	smmu->test_unmap_sync_failures=0;
	check(t,iommu_unmap_device(a,0xb70000,2*PAGE_SIZE)==0&&smmu->unmap_done&&
		iommu_iova_to_phys_device(a,0xb71000)==0xc71000,
		"a foreign unmap cannot retire another attachment's fence");
	check(t,iommu_unmap_device(b,0xb70000,2*PAGE_SIZE)==PAGE_SIZE&&
		!smmu->unmap_done&&iommu_iova_to_phys_device(b,0xb70000)==UINT64_MAX,
		"the origin retry retires its fenced page");
	mapped_b=false;
	check(t,iommu_unmap_device(a,0xb71000,PAGE_SIZE)==PAGE_SIZE&&
		iommu_iova_to_phys_device(a,0xb71000)==UINT64_MAX,
		"the foreign page retires independently after fence recovery");
	mapped_a=false;
out:
	smmu->test_unmap_sync_failures=0;
	if(mapped_a)iommu_unmap_device(a,0xb71000,PAGE_SIZE);
	if(mapped_b)iommu_unmap_device(b,0xb70000,2*PAGE_SIZE);
	return r;
}

/* A direct fence must likewise be recovered only by its origin attachment; a
 * foreign direct release waits, and the origin's own recovery frees the page
 * without a use-after-free (MF2 2b ref kind + 2a page lifetime). */
static int alias_foreign_direct_fence_blocks_release(alias_fixture*t,device*a,device*b){
	const iommu_domain*domain=iommu_device_domain(b);
	arm_smmu_domain*smmu=domain->private;
	iommu_attachment**attachments=NULL;
	iommu_attachment*origin=NULL,*foreign=NULL;
	size_t count=0;
	int r=0;
	check(t,!iommu_attachment_snapshot_get(b,&attachments,&count)&&count==1,
		"snapshot the direct fence origin");
	origin=attachments[0];
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_attachment_snapshot_get(a,&attachments,&count)&&count==1,
		"snapshot the foreign attachment");
	foreign=attachments[0];
	iommu_attachment_snapshot_put(attachments,count);
	attachments=NULL;
	check(t,!iommu_owned_direct_get(origin,0xb80000,0xc80000)&&
		iommu_iova_to_phys_device(b,0xb80000)==0xc80000,
		"seed a direct region owned by the peer");
	smmu->test_unmap_sync_failures=1;
	check(t,iommu_owned_direct_put(origin)==EIO&&smmu->unmap_done,
		"the peer's failed direct unmap fences the shared group");
	smmu->test_unmap_sync_failures=0;
	check(t,iommu_owned_direct_put(foreign)==EBUSY&&smmu->unmap_done,
		"a foreign direct release cannot retire another attachment's fence");
	check(t,!iommu_owned_direct_put(origin)&&!smmu->unmap_done&&
		iommu_iova_to_phys_device(b,0xb80000)==UINT64_MAX,
		"the origin recovers its own direct fence without a page UAF");
out:
	if(attachments)iommu_attachment_snapshot_put(attachments,count);
	smmu->test_unmap_sync_failures=0;
	if(iommu_device_is_attached(b))iommu_owned_direct_put(origin);
	return r;
}

static int alias_run(alias_fixture*t,bool masked){
	device*a=NULL,*b=NULL,*c=NULL;
	const iommu_domain*domain=NULL;
	uint64_t msi,again;
	int r=0,cleanup;
	bool mapped=false;
	t->owner=device_create_by_driver(&alias_driver);
	t->smmu=device_create_by_driver(&alias_driver);
	check(t,t->owner&&t->smmu,"allocate fixture devices");
	snprintf(t->owner->id,sizeof(t->owner->id),"pci-alias-host-%u",masked);
	snprintf(t->smmu->id,sizeof(t->smmu->id),"pci-alias-smmu-%u",masked);
	check(t,!alias_tree(t,masked),"build aliased and isolated requester maps");
	check(t,!device_register(drv_system,t->smmu)&&!driver_call_probe(t->smmu)&&
		!device_register(drv_system,t->owner)&&!driver_call_probe(t->owner),"start RAM devices");
	t->hw=(arm_smmu_hw){.dev=t->smmu,.profile=&alias_profile,
		.base=(uint8_t*)t->registers,.size=sizeof(t->registers),.pgshift=12,.numpage=2,
		.num_context_banks=8,.iova_bits=39,.pa_mask=0xffffffffffffULL,
		.num_mapping_groups=8,.streamid_mask=0x7fff,.smr_mask_mask=0x7fff,
		.stream_match=true,.streams=t->streams};
	mutex_init(&t->hw.lock,"pci-alias-smmu");
	direct_fixture=t;
	memcpy(&alias_ops,&smmu_ops,sizeof(alias_ops));
	alias_ops.attach_dev=alias_attach;
	alias_ops.remap=alias_remap;
	alias_ops.flush_all=alias_flush_all;
	remap_fixture=t;
	t->provider=(iommu_provider){.dev=t->smmu,.ops=&alias_ops,.iommu_cells=2,.private=&t->hw};
	check(t,!iommu_provider_register(&t->provider),"register native SMMU RAM backend");
	check(t,!alias_direct_regions(t),"direct-region ownership and attach rollback");
	for(unsigned i=0;i<5;i++){
		uint32_t id=0x7410fffe,class=i?0xff000001:0x06040001;
		memcpy(t->config[i],&id,4);
		memcpy(t->config[i]+8,&class,4);
	}
	t->config[0][0xe]=PCI_HEADER_TYPE_BRIDGE;
	t->config[0][0x19]=1,t->config[0][0x1a]=1;
	t->host=(pci_host_bridge){.dev=t->owner,.sysdata=t,.ops={.read=alias_read,.write=alias_write},
		.bus_start=0,.bus_end=1,.of_fdt=t->tree,.of_node=t->owner->of.node};
	r=EEXIST;
	for(unsigned segment=0xff60;segment<0xff80&&r==EEXIST;segment++){
		t->host.domain.number=segment;
		r=pci_register_host_bridge(&t->host);
	}
	t->registered=!r||pci_host_registration_pending(&t->host);
	check(t,!r&&t->host.root_bus&&t->host.root_bus->devices,"enumerate bridge topology");
	for(pci_bus*bus=t->host.domain.buses;bus;bus=bus->next)if(bus->number==1)
		for(pci_dev*p=bus->devices;p;p=p->next)
			if(p->devfn<=24)t->endpoints[p->devfn>>3]=p;
	check(t,t->endpoints[0]&&t->endpoints[1]&&t->endpoints[2]&&t->endpoints[3],
		"enumerate four downstream functions");
	a=pci_dma_device(t->endpoints[0]),b=pci_dma_device(t->endpoints[1]),c=pci_dma_device(t->endpoints[2]);
	check(t,!pci_iommu_attach_device(t->endpoints[0]),"attach first alias");
	domain=iommu_device_domain(a);
	check(t,domain&&!domain->dma_direct&&!((arm_smmu_domain*)domain->private)->shared,
		"PCI default domain is translated and initially private");
	check(t,!pci_iommu_attach_device(t->endpoints[1])&&iommu_device_domain(b)==domain,
		"second PCI requester shares its stream owner's default domain");
	check(t,!pci_iommu_attach_device(t->endpoints[2])&&iommu_device_domain(c)!=domain,
		"unaliased requester keeps a separate default domain");
	check(t,pci_iommu_attach_device(t->endpoints[3])==EBUSY&&
		!iommu_device_is_attached(pci_dma_device(t->endpoints[3])),
		"a stream spanning two live groups cannot merge active domains");
	check(t,!iommu_map_device(b,0x200000,0x300000,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE),
		"map DMA through surviving alias");
	mapped=true;
	check(t,iommu_iova_to_phys_device(a,0x200031)==0x300031&&
		iommu_iova_to_phys_device(c,0x200031)==UINT64_MAX,"aliases share translations with isolation");
	check(t,!iommu_map_msi(a,0x400040,UINT32_MAX,&msi)&&
		!iommu_map_msi(b,0x400040,UINT32_MAX,&again)&&again==msi,"aliases reuse one MSI mapping");
	((arm_smmu_domain*)domain->private)->unmap_done=PAGE_SIZE;
	check(t,iommu_detach_device(a)==EBUSY&&iommu_device_domain(a)==domain,
		"failed detach preserves alias membership");
	((arm_smmu_domain*)domain->private)->unmap_done=0;
	check(t,!iommu_detach_device(a)&&iommu_device_domain(b)==domain&&
		iommu_iova_to_phys_device(b,0x200031)==0x300031&&
		iommu_iova_to_phys_device(b,msi)==0x400040,"detach one alias retains live peer DMA and MSI");
	check(t,!pci_iommu_attach_device(t->endpoints[0])&&iommu_device_domain(a)==domain,
		"reattach rejoins the surviving default domain");
	check(t,iommu_unmap_device(b,0x200000,PAGE_SIZE)==PAGE_SIZE,"retire peer mapping");
	mapped=false;
	check(t,!alias_dma_share(t,a,b,false,false)&&
		!alias_dma_share(t,a,b,true,false)&&
		!alias_dma_share(t,a,b,false,true),
		"real DMA mappings share one physical page across alias peers");
	check(t,!alias_detach_during_map(t,a,b),
		"deterministically detach an alias during a peer map");
	check(t,!alias_reservation_remap_detach(t,a),
		"reservation, failed remap, rollback and detach release in order");
	check(t,!alias_dma_remap(t,a),
		"deterministically fail and retry a live shared remap");
	check(t,!alias_remap_recovery(t,a),"recover failed native remap synchronization and rollback");
	check(t,!alias_pending_ledger(t,a,b),
		"ledger reference waits for provider recovery");
	check(t,!alias_noop_unmap_fence(t,a),
		"an untracked no-op unmap does not fence the group");
	check(t,!alias_many_pages(t,a),"many pages are looked up in short time");
	check(t,!alias_multirun_retire_retry(t,a),
		"a multi-run retire retry completes the original request");
	check(t,!alias_midfence_retire_retry(t,a,b),
		"a mid-request retire fence recovers on the original request");
	check(t,!alias_map_retire_race(t,a,b),
		"a racing retire cannot orphan a committed provider PTE");
	check(t,!alias_direct_fence_retry_detach(t,c),
		"a direct fence recovers on retry without a page use-after-free");
	check(t,!alias_direct_range_flush(t,c),
		"a direct region is invalidated once, also when it fails midway");
	check(t,!alias_foreign_normal_fence_blocks_detach(t,a,b),
		"a foreign detach waits for the origin's normal fence");
	check(t,!alias_foreign_unmap_fence(t,a,b),
		"a foreign unmap cannot retire the origin's retained fence");
	check(t,!alias_foreign_direct_fence_blocks_release(t,a,b),
		"a foreign direct release waits for the origin's direct fence");
	check(t,!alias_own_normal_fence_with_direct_refs_detaches(t,c),
		"detach recovers an own normal fence before direct refs");
	check(t,!alias_detach_untracked_pending(t,c),
		"detach recovers an untracked pending unmap");
	check(t,!iommu_detach_device(b)&&iommu_iova_to_phys_device(a,msi)==0x400040,
		"reverse detach order retains MSI until the last alias");
	unsigned bank=((arm_smmu_domain*)domain->private)->context_bank;
	check(t,!iommu_detach_device(a)&&!t->hw.context_owned[bank],"last alias releases context and page table");
out:
	if(remap_fixture==t)remap_fixture=NULL;
	if(direct_fixture==t)direct_fixture=NULL;
	dma_iommu_test_set_hook(NULL,NULL);
	if(domain&&a&&iommu_device_is_attached(a))((arm_smmu_domain*)domain->private)->unmap_done=0;
	if(mapped&&b)iommu_unmap_device(b,0x200000,PAGE_SIZE);
	if(t->registered){cleanup=pci_unregister_host_bridge(&t->host);if(cleanup)r=cleanup;else t->registered=false;}
	if(t->provider.registered){cleanup=iommu_provider_unregister(&t->provider);if(cleanup)r=cleanup;}
	if(!t->registered&&!t->provider.registered){
		if(t->owner&&t->owner->parent)device_unregister(t->owner);
		if(t->smmu&&t->smmu->parent)device_unregister(t->smmu);
	}
	log_info("PCI stream aliases masked=%u checks=%u failed=%u result=%d",masked,t->checks,t->failed,r);
	return r;
}

static int pci_stream_alias_selftest(void){
	bool expected=false;
	int r;
	if(!__atomic_compare_exchange_n(&running,&expected,true,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
	r=alias_run(&fixtures[0],false);
	if(!r)r=alias_run(&fixtures[1],true);
	__atomic_store_n(&running,false,__ATOMIC_RELEASE);
	return r;
}

REGISTER_DRIVER_SELFTEST(pci_stream_alias,"pci-stream-alias","Aliased PCI default-domain lifetime",
	pci_stream_alias_selftest,SELFTEST_DEFAULT);
