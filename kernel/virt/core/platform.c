/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/platform.h>
#include<errno.h>
#include<string.h>

static bool power_of_two(uint64_t value){
	return value&&!(value&(value-1));
}

static bool valid_name(const char*name){
	return name&&*name;
}

static bool listed(const char*const*names,size_t count,const char*name){
	if(!name||!count||!names)return false;
	for(size_t i=0;i<count;i++)if(names[i]&&!strcmp(names[i],name))return true;
	return false;
}

static bool overlaps(uint64_t first,uint64_t first_size,uint64_t second,uint64_t second_size){
	/* An absent window takes no room. */
	if(!first_size||!second_size)return false;
	return first<second+second_size&&second<first+first_size;
}

int virt_platform_validate(const virt_platform*platform){
	virt_platform_gic gic;
	if(!platform||!valid_name(platform->architecture)||!valid_name(platform->provider))return EINVAL;
	if(!platform->max_vcpus||platform->max_vcpus>512)return EINVAL;
	if(platform->min_ipa_bits<32||platform->max_ipa_bits>52||platform->min_ipa_bits>platform->max_ipa_bits)return EINVAL;
	if(!platform->max_memory_size||!power_of_two(platform->page_size)||!power_of_two(platform->allocation_alignment))return EINVAL;
	if(!power_of_two(platform->image_alignment)||!power_of_two(platform->dtb_capacity))return EINVAL;
	if(!platform->run_model||(strcmp(platform->run_model,"bounded")&&strcmp(platform->run_model,"proxy")))return EINVAL;
	if(!strcmp(platform->run_model,"bounded")&&!platform->max_budget_us)return EINVAL;
	if(!strcmp(platform->run_model,"proxy")&&platform->max_budget_us)return EINVAL;
	if(platform->ram_base_min>platform->ram_base_max)return EINVAL;
	if(platform->ram_base_default<platform->ram_base_min||platform->ram_base_default>platform->ram_base_max)return EINVAL;
	if(!power_of_two(platform->ram_alignment)||!power_of_two(platform->shared_alignment))return EINVAL;
	if((platform->ram_base_default|platform->ram_base_min|platform->ram_base_max)&(platform->ram_alignment-1))return EINVAL;
	if(!platform->shared_min_size||platform->shared_min_size>platform->shared_max_size)return EINVAL;
	if(platform->shared_min_size&(platform->shared_alignment-1))return EINVAL;
	if(!platform->max_devices||platform->max_devices>64)return EINVAL;
	if(platform->mmio_size&&platform->mmio_base+platform->mmio_size<platform->mmio_base)return EINVAL;
	if(platform->mmio_size&&!power_of_two(platform->mmio_alignment))return EINVAL;
	if(platform->mmio_base&(platform->mmio_alignment-1))return EINVAL;
	gic=platform->gic;
	if(gic.version>3)return EINVAL;
	if(gic.version<2){
		if(gic.dist_size||gic.redist_size||gic.redist_stride||gic.cpuif_size)return EINVAL;
	}else{
		if(gic.version==2&&(gic.redist_size||gic.redist_stride))return EINVAL;
		if(gic.version==3&&(!gic.dist_size||!gic.redist_size||!gic.redist_stride||gic.cpuif_size))return EINVAL;
		if(gic.dist_size&&gic.dist_base+gic.dist_size<gic.dist_base)return EINVAL;
		if(gic.redist_size&&gic.redist_base+gic.redist_size<gic.redist_base)return EINVAL;
		/* Every configured CPU needs a redistributor of its own. */
		if(gic.version==3&&gic.redist_size<(uint64_t)platform->max_vcpus*gic.redist_stride)return EINVAL;
	}
	if(platform->spi_first<32||!platform->spi_count||platform->spi_first+platform->spi_count>1021)return EINVAL;
	if(!platform->psci_conduit||(strcmp(platform->psci_conduit,"hvc")&&
		strcmp(platform->psci_conduit,"smc")&&strcmp(platform->psci_conduit,"none")))return EINVAL;
	for(unsigned i=0;i<VIRT_PLATFORM_TIMERS;i++){
		int32_t ppi=platform->timer_ppis[i];
		if(ppi==-1)continue;
		if(ppi<16||ppi>1020)return EINVAL;
		if(!platform->timer_flags[i])return EINVAL;
	}
	if(!platform->counter_hz)return EINVAL;
	if(!platform->memory_models_count||!listed(platform->memory_models,platform->memory_models_count,platform->default_memory_model))return EINVAL;
	if(!platform->boot_formats_count)return EINVAL;
	/* Every allowed placement of the whole RAM must clear the apertures. */
	uint64_t span=platform->ram_base_max-platform->ram_base_min;
	uint64_t ram_size=span+platform->max_memory_size;
	if(ram_size<span)return EINVAL;
	if(overlaps(platform->ram_base_min,ram_size,platform->mmio_base,platform->mmio_size))return EINVAL;
	if(overlaps(platform->ram_base_min,ram_size,gic.dist_base,gic.dist_size))return EINVAL;
	if(overlaps(platform->ram_base_min,ram_size,gic.redist_base,gic.redist_size))return EINVAL;
	if(overlaps(platform->mmio_base,platform->mmio_size,gic.dist_base,gic.dist_size))return EINVAL;
	if(overlaps(platform->mmio_base,platform->mmio_size,gic.redist_base,gic.redist_size))return EINVAL;
	return 0;
}
