// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "pci-stream-alias-test"
#include "../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include "../../drivers/pci/pci-internal.h"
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
	unsigned checks,failed;
	bool registered;
}alias_fixture;

static alias_fixture fixtures[2];
static bool running;
static const arm_smmu_profile alias_profile={.version=ARM_SMMU_V2};
static const driver alias_driver={.id="pci-alias-ram",.name="PCI alias RAM fixture",.type=DRIVER_GENERIC};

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
	t->owner->of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/host")};
	t->smmu->of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/iommu")};
	return 0;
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

	dma_a = dma_map_single(a, (uint8_t *)cpu + offset_a, 128,
			       DMA_TO_DEVICE);
	check(t, dma_a == physical + offset_a, "map first alias DMA range");
	mapped_a = true;
	dma_b = dma_map_single(b, (uint8_t *)cpu + offset_b, 128,
			       DMA_BIDIRECTIONAL);
	check(t, dma_b == physical + offset_b, "map second alias DMA range");
	mapped_b = true;
	check(t, iommu_iova_to_phys_device(a, dma_b + 17) ==
		page + offset_b + 17 &&
		iommu_iova_to_phys_device(b, dma_a + 17) ==
		page + offset_a + 17,
		"both aliases translate every live page owner");

	if (reverse) {
		dma_unmap_single(b, dma_b, 128, DMA_BIDIRECTIONAL);
		mapped_b = false;
		check(t, dma_device_has_mappings(a) &&
			!dma_device_has_mappings(b) &&
			iommu_iova_to_phys_device(a, dma_a + 17) ==
			page + offset_a + 17,
			"reverse unmap preserves the first alias translation");
		dma_unmap_single(a, dma_a, 128, DMA_TO_DEVICE);
		mapped_a = false;
	} else {
		dma_unmap_single(a, dma_a, 128, DMA_TO_DEVICE);
		mapped_a = false;
		check(t, !dma_device_has_mappings(a) &&
			dma_device_has_mappings(b) &&
			iommu_iova_to_phys_device(b, dma_b + 17) ==
			page + offset_b + 17,
			"forward unmap preserves the second alias translation");
		dma_unmap_single(b, dma_b, 128, DMA_BIDIRECTIONAL);
		mapped_b = false;
	}
	check(t, iommu_iova_to_phys_device(a, dma_a) == UINT64_MAX,
		"last alias unmap retires the shared translation");
out:
	if (mapped_a)
		dma_unmap_single(a, dma_a, 128, DMA_TO_DEVICE);
	if (mapped_b)
		dma_unmap_single(b, dma_b, 128, DMA_BIDIRECTIONAL);
	if (cpu)
		mm_mem_free(cpu);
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
	t->provider=(iommu_provider){.dev=t->smmu,.ops=&smmu_ops,.iommu_cells=2,.private=&t->hw};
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
	check(t,!iommu_detach_device(b)&&iommu_iova_to_phys_device(a,msi)==0x400040,
		"reverse detach order retains MSI until the last alias");
	unsigned bank=((arm_smmu_domain*)domain->private)->context_bank;
	check(t,!iommu_detach_device(a)&&!t->hw.context_owned[bank],"last alias releases context and page table");
out:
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
