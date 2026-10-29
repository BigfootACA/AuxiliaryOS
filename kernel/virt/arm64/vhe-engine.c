/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/platform.h>
#include<arch/arm64/native-virt.h>

extern const virt_engine_ops arm64_vhe_ops;

static const char*const vhe_memory_models[]={"host"};
static const char*const vhe_boot_formats[]={"image","raw"};

virt_platform arm64_vhe_platform={
	.architecture="arm64",
	.provider="arm64-vhe",
	.max_vcpus=64,
	.min_ipa_bits=VIRT_MEMORY_MIN_IPA_BITS,
	.max_ipa_bits=48,
	.max_memory_size=128ULL<<20,
	.run_model="bounded",
	.max_budget_us=ARM64_NATIVE_MAX_BUDGET_US,
	.page_size=4096,
	.allocation_alignment=2ULL<<20,
	.image_alignment=2ULL<<20,
	.dtb_capacity=1ULL<<20,
	.ram_base_min=0x40000000,
	.ram_base_max=0x40000000,
	.ram_base_default=0x40000000,
	.ram_alignment=2ULL<<20,
	.shared_alignment=2ULL<<20,
	.shared_min_size=2ULL<<20,
	.shared_max_size=128ULL<<20,
	.max_devices=64,
	.mmio_base=0x09000000,
	.mmio_size=0x01000000,
	.mmio_alignment=0x10000,
	.gic={.version=3,.dist_base=0x08000000,.dist_size=0x10000,
		.redist_base=0x080a0000,.redist_size=0x0800000,.redist_stride=0x20000},
	.spi_first=32,.spi_count=224,
	.psci_conduit="hvc",
	.timer_ppis={29,30,27,26},
	.timer_flags={4,4,4,4},
	.memory_models=vhe_memory_models,.memory_models_count=1,
	.default_memory_model="host",
	.boot_formats=vhe_boot_formats,.boot_formats_count=2,
};

REGISTER_VIRT_PLATFORM(vhe,arm64_vhe_platform);

static const virt_engine vhe_engine={
	.name="arm64-vhe",
	.kind=VIRT_ENGINE_ARM64_VHE,
	.priority=70,
	.ops=&arm64_vhe_ops,
};

REGISTER_VIRT_ENGINE(vhe_engine);
