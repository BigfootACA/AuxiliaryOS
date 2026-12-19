// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "pci-stream-alias-test"
#include "../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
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
}alias_fixture;

static alias_fixture fixtures[2];
static alias_fixture*remap_fixture;
static iommu_ops alias_ops;
static bool running;
static const arm_smmu_profile alias_profile={.version=ARM_SMMU_V2};
static const driver alias_driver={.id="pci-alias-ram",.name="PCI alias RAM fixture",.type=DRIVER_GENERIC};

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
	return 0;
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
	check(t,!race.map_result,"finish a pinned DMA map during detach drain");
	check(t,race.detach_result==EBUSY,
		"detach rolls back when the pinned map publishes a DMA mapping");
	check(t,iommu_device_domain(b)==iommu_device_domain(a),
		"failed detach republishes the shared alias domain");
	check(t,dma_device_has_mappings(a)&&dma_device_has_mappings(b),
		"the in-flight map is visible in the DMA ledger after detach drain");
	check(t,iommu_iova_to_phys_device(a,race.dma+17)==page+0x180+17,
		"the peer sees the completed pinned DMA translation");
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
	memcpy(&alias_ops,&smmu_ops,sizeof(alias_ops));
	alias_ops.remap=alias_remap;
	remap_fixture=t;
	t->provider=(iommu_provider){.dev=t->smmu,.ops=&alias_ops,.iommu_cells=2,.private=&t->hw};
	check(t,!iommu_provider_register(&t->provider),"register native SMMU RAM backend");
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
	check(t,!iommu_detach_device(b)&&iommu_iova_to_phys_device(a,msi)==0x400040,
		"reverse detach order retains MSI until the last alias");
	unsigned bank=((arm_smmu_domain*)domain->private)->context_bank;
	check(t,!iommu_detach_device(a)&&!t->hw.context_owned[bank],"last alias releases context and page table");
out:
	if(remap_fixture==t)remap_fixture=NULL;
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
