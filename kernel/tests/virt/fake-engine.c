/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A deterministic provider used by the ipcbus bus selftest when no hardware
 * virt provider is available.  It is linked only with FULL_SELFTEST. */

#include<kernel/virt/engine.h>
#include<kernel/virt/memory.h>
#include<kernel/virt/platform.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool enabled;
static unsigned drop_after_probes;

typedef struct fake_vm{
	void*memory;
	size_t size;
	bool booted;
}fake_vm;

typedef struct fake_cpu{
	fake_vm*vm;
}fake_cpu;

static const char*const fake_models[]={"host"};
static const char*const fake_formats[]={"image"};
static const virt_platform fake_platform={
	.architecture="arm64",.provider="virt-selftest",.max_vcpus=4,
	.min_ipa_bits=32,.max_ipa_bits=40,.max_memory_size=16U<<20,
	.run_model="bounded",.max_budget_us=10000,
	.page_size=4096,.allocation_alignment=4096,.image_alignment=4096,
	.dtb_capacity=1U<<20,.ram_base_min=0x40000000,
	.ram_base_max=0x40000000,.ram_base_default=0x40000000,
	.ram_alignment=4096,.shared_alignment=4096,.shared_min_size=4096,
	.shared_max_size=16U<<20,.max_devices=4,
	.mmio_base=0x09000000,.mmio_size=0x40000,.mmio_alignment=0x10000,
	.gic={.version=3,.dist_base=0x08000000,.dist_size=0x10000,
		.redist_base=0x080a0000,.redist_size=0x80000,.redist_stride=0x20000},
	.spi_first=32,.spi_count=224,.psci_conduit="hvc",
	.timer_ppis={29,30,27,26},.timer_flags={4,4,4,4},.counter_hz=1000000,
	.memory_models=fake_models,.memory_models_count=1,
	.default_memory_model="host",.boot_formats=fake_formats,
	.boot_formats_count=1,
};

void virt_bus_test_enable_fake_engine(void){
	__atomic_store_n(&drop_after_probes,0,__ATOMIC_RELEASE);
	__atomic_store_n(&enabled,true,__ATOMIC_RELEASE);
}
void virt_bus_test_disable_fake_engine(void){
	__atomic_store_n(&drop_after_probes,0,__ATOMIC_RELEASE);
	__atomic_store_n(&enabled,false,__ATOMIC_RELEASE);
}
bool virt_bus_test_fake_engine_enabled(void){return __atomic_load_n(&enabled,__ATOMIC_ACQUIRE);}
void virt_bus_test_fake_engine_drop_during_create(void){
	/* Namespace preparation probes once; Create must observe the lost provider next. */
	__atomic_store_n(&drop_after_probes,2,__ATOMIC_RELEASE);
}

static int probe(virt_engine_info*info){
	if(!__atomic_load_n(&enabled,__ATOMIC_ACQUIRE))return ENODEV;
	unsigned remaining=__atomic_load_n(&drop_after_probes,__ATOMIC_ACQUIRE);
	if(remaining&&__atomic_sub_fetch(&drop_after_probes,1,__ATOMIC_ACQ_REL)==0){
		__atomic_store_n(&enabled,false,__ATOMIC_RELEASE);
		return ENODEV;
	}
	*info=(virt_engine_info){
		.platform=&fake_platform,.name="virt-selftest",.kind=VIRT_ENGINE_ARM64_NVHE,
		.architecture=VIRT_ARCH_ARM64,.features=VIRT_ENGINE_BOUNDED_RUN,
		.capabilities=VIRT_CAP_DEDICATED_MEMORY|VIRT_CAP_IMAGE_BOOT|
			VIRT_CAP_MEMORY_SHARE,
		.run_model=VIRT_RUN_BOUNDED,
		.max_vcpus=fake_platform.max_vcpus,.min_ipa_bits=fake_platform.min_ipa_bits,
		.max_ipa_bits=fake_platform.max_ipa_bits,.max_budget_us=10000,
		.max_memory_size=fake_platform.max_memory_size,
	};
	return 0;
}

static int create_vm(virt_memory_view*memory,void**out){
	(void)memory;
	fake_vm*vm=calloc(1,sizeof(*vm));
	if(!vm)return ENOMEM;
	*out=vm;
	return 0;
}

static int destroy_vm(void*backend){
	fake_vm*vm=backend;
	if(vm){free(vm->memory);free(vm);}
	return 0;
}

static int replace_memory(void*backend,virt_memory_view*memory){
	(void)backend;(void)memory;return 0;
}

static int invalidate_memory(void*backend){(void)backend;return 0;}

static int create_vcpu(void*backend,unsigned id,void**out){
	fake_vm*vm=backend;
	fake_cpu*cpu;
	if(!vm||id>=fake_platform.max_vcpus)return EINVAL;
	if(!(cpu=calloc(1,sizeof(*cpu))))return ENOMEM;
	cpu->vm=vm;*out=cpu;return 0;
}

static void destroy_vcpu(void*backend){free(backend);}
static int state_unavailable(void*backend,void*state){
	(void)backend;(void)state;return ENOTSUP;
}
static int set_state_unavailable(void*backend,const void*state){
	(void)backend;(void)state;return ENOTSUP;
}
static int run(void*backend,unsigned budget,virt_exit*exit){
	fake_vm*vm=backend;
	(void)budget;
	if(!vm||!exit)return EINVAL;
	if(!vm->booted)return EBUSY;
	exit->reason=VIRT_EXIT_SHUTDOWN;
	return 0;
}
static void stop(void*backend){(void)backend;}
static int alloc_memory(void*backend,size_t size){
	fake_vm*vm=backend;
	if(!vm||vm->memory||!size)return EINVAL;
	vm->memory=calloc(1,size);
	if(!vm->memory)return ENOMEM;
	vm->size=size;return 0;
}
static int copy_memory(void*backend,size_t offset,void*data,size_t size,bool write){
	fake_vm*vm=backend;
	if(!vm||!vm->memory||offset>vm->size||size>vm->size-offset)return EINVAL;
	if(write)memcpy((uint8_t*)vm->memory+offset,data,size);
	else memcpy(data,(uint8_t*)vm->memory+offset,size);
	return 0;
}
static int boot(void*backend,const virt_boot*config){
	fake_vm*vm=backend;
	if(!vm||!config||!config->dtb_size)return EINVAL;
	vm->booted=true;
	return 0;
}
static int halt(void*backend){
	fake_vm*vm=backend;
	if(!vm)return EINVAL;
	vm->booted=false;
	return 0;
}
static int reset(void*backend){
	fake_vm*vm=backend;
	if(!vm)return EINVAL;
	vm->booted=false;
	return 0;
}
static int reclaim(void*backend){
	fake_vm*vm=backend;
	if(!vm)return EINVAL;
	free(vm->memory);vm->memory=NULL;vm->size=0;vm->booted=false;return 0;
}
static int complete(void*backend,uint64_t data,bool fault){
	(void)backend;(void)data;(void)fault;return 0;
}
static int doorbell(void*backend,unsigned label,uint64_t flags){
	(void)backend;(void)label;(void)flags;return ENOTSUP;
}
static int irq_level(void*backend,unsigned irq,bool asserted){
	(void)backend;(void)irq;(void)asserted;return ENOTSUP;
}
static int shutdown_vm(void*backend){return reclaim(backend);}

static const virt_engine_ops fake_ops={
	.probe=probe,.create_vm=create_vm,.destroy_vm=destroy_vm,
	.replace_memory=replace_memory,.invalidate_memory=invalidate_memory,
	.create_vcpu=create_vcpu,.destroy_vcpu=destroy_vcpu,
	.get_state=state_unavailable,.set_state=set_state_unavailable,
	.run=run,.stop=stop,.alloc_memory=alloc_memory,.copy_memory=copy_memory,
	.boot=boot,.halt_vm=halt,.reset_vm=reset,.reclaim_memory=reclaim,
	.complete_mmio=complete,.doorbell=doorbell,.set_irq_level=irq_level,
	.shutdown_vm=shutdown_vm,
};

static const virt_engine fake_engine={
	.name="virt-selftest",.kind=VIRT_ENGINE_ARM64_NVHE,.priority=1,
	.ops=&fake_ops,
};

REGISTER_VIRT_ENGINE(fake_engine);
