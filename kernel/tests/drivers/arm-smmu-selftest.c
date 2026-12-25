/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/iommu/iommu-core.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/unusable.h>
#include<crc.h>
#include<stdio.h>

static int arm_smmu_test_leaf(arm_lpae_pgtable *table,uint64_t iova,uint64_t *pte){
	arm_lpae_page *page = table->root, *child;
	uint64_t descriptor;
	unsigned int index;

	for (unsigned int level = table->start_level; level <= 3; level++) {
		index = (iova >> (ARM_LPAE_PAGE_SHIFT + 9 * (3 - level))) & 511;
		descriptor = page->entries[index];
		if ((descriptor & 3) != 3)
			return ENOENT;
		if (level == 3) {
			*pte = descriptor;
			return 0;
		}
		for (child = table->pages; child; child = child->next)
			if (child->dma == (descriptor & ARM_LPAE_ADDR_MASK))
				break;
		if (!child)
			return EFAULT;
		page = child;
	}
	return EFAULT;
}

static bool arm_smmu_test_access(uint64_t pte, bool unprivileged, bool write)
{
	if (!(pte & BIT(0)) || (unprivileged && !(pte & BIT(6))))
		return false;
	return !write || !(pte & BIT(7));
}

static int arm_smmu_pgtable_selftest(void)
{
	const unsigned int widths[] = { 32, 39, 48 };
	const uint64_t iova = 0x1ff000, rw_phys = 0x12345000;
	const uint64_t ro_phys = 0x34567000, page_size = ARM_LPAE_PAGE_SIZE;
	const uint64_t xn = BIT(53) | BIT(54);
	arm_lpae_pgtable table;
	device dev = { 0 };
	uint64_t rw_pte, ro_pte, exec_pte, io_pte;
	int r;

	for (unsigned int width = 0; width < ARRAY_SIZE(widths); width++) {
		r=arm_lpae_pgtable_init(&table,&dev,widths[width],UINT64_C(0x0000ffffffffffff));
		if (r)
			return r;
		r=arm_lpae_map(&table,iova,rw_phys,page_size,IOMMU_READ|IOMMU_WRITE|IOMMU_CACHE|IOMMU_NOEXEC);
		if (r)
			goto destroy;
		r=arm_lpae_map(&table,iova+page_size,ro_phys,page_size,IOMMU_READ|IOMMU_NOEXEC);
		if (r)
			goto destroy;
		r=arm_lpae_map(&table,iova+2*page_size,rw_phys,page_size,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
		if (r)
			goto destroy;
		r=arm_lpae_map(&table,iova+3*page_size,ro_phys,page_size,IOMMU_READ|IOMMU_WRITE|IOMMU_MMIO);
		if (r)
			goto destroy;
		r = arm_smmu_test_leaf(&table, iova, &rw_pte);
		if (r)
			goto destroy;
		r = arm_smmu_test_leaf(&table, iova + page_size, &ro_pte);
		if (r)
			goto destroy;
		r = arm_smmu_test_leaf(&table, iova + 2 * page_size, &exec_pte);
		if (r)
			goto destroy;
		r = arm_smmu_test_leaf(&table, iova + 3 * page_size, &io_pte);
		if (r)
			goto destroy;
		if(
			!arm_smmu_test_access(rw_pte,true,false)||
			!arm_smmu_test_access(rw_pte,true,true)||
			!arm_smmu_test_access(rw_pte,false,false)||
			!arm_smmu_test_access(rw_pte,false,true)||
			!arm_smmu_test_access(ro_pte,true,false)||
			arm_smmu_test_access(ro_pte,true,true)||
			!arm_smmu_test_access(ro_pte,false,false)||
			arm_smmu_test_access(ro_pte,false,true)||
			arm_smmu_test_access(exec_pte,true,false)||
			arm_smmu_test_access(exec_pte,true,true)||
			!arm_smmu_test_access(exec_pte,false,false)||
			!arm_smmu_test_access(exec_pte,false,true)||
			(rw_pte&xn)!=xn||(ro_pte&xn)!=xn||
			((rw_pte>>2)&7)!=1||((ro_pte>>2)&7)!=2||
			((exec_pte>>2)&7)!=2||(exec_pte&xn)||((io_pte>>2)&7)!=0||
			(rw_pte&(3ULL<<8))!=ARM_LPAE_SH_ISH||
			(ro_pte&(3ULL<<8))!=ARM_LPAE_SH_OSH||
			(exec_pte&(3ULL<<8))!=ARM_LPAE_SH_OSH||
			(io_pte&(3ULL<<8))!=ARM_LPAE_SH_OSH||
			!(rw_pte&ro_pte&exec_pte&io_pte&BIT(11))||
			((SMMU_MAIR>>16)&255)!=0x44||
			arm_lpae_iova_to_phys(&table,iova+123)!=rw_phys+123||
			arm_lpae_iova_to_phys(&table,iova+page_size+456)!=ro_phys+456
		){
			r = EIO;
			goto destroy;
		}
		/* An exact mapping matches; another target, other attributes or a hole do not. */
		if(
			arm_lpae_mapping_matches(&table,iova,rw_phys,page_size,
				IOMMU_READ|IOMMU_WRITE|IOMMU_CACHE|IOMMU_NOEXEC)||
			arm_lpae_mapping_matches(&table,iova+page_size,ro_phys,page_size,IOMMU_READ|IOMMU_NOEXEC)||
			arm_lpae_mapping_matches(&table,iova,ro_phys,page_size,
				IOMMU_READ|IOMMU_WRITE|IOMMU_CACHE|IOMMU_NOEXEC)!=EEXIST||
			arm_lpae_mapping_matches(&table,iova,rw_phys,page_size,IOMMU_READ)!=EEXIST||
			arm_lpae_mapping_matches(&table,iova+page_size,ro_phys,page_size,IOMMU_READ)!=EEXIST||
			arm_lpae_mapping_matches(&table,iova+4*page_size,rw_phys,page_size,IOMMU_READ)!=ENOENT||
			arm_lpae_mapping_matches(&table,iova+3*page_size,ro_phys,2*page_size,
				IOMMU_READ|IOMMU_WRITE|IOMMU_MMIO)!=ENOENT||
			arm_lpae_mapping_matches(&table,iova+1,rw_phys,page_size,IOMMU_READ)!=EINVAL
		){
			r = EIO;
			goto destroy;
		}
		if(
			arm_lpae_unmap(&table,iova,4*page_size)!=4*page_size||
			arm_lpae_iova_to_phys(&table,iova)!=UINT64_MAX||
			arm_lpae_iova_to_phys(&table,iova+page_size)!=UINT64_MAX
		)
			r = EIO;
destroy:
		arm_lpae_pgtable_destroy(&table);
		if (r)
			return r;
	}
	return 0;
}


static __attribute__((noinline)) int arm_smmu_block_selftest(void)
{
	arm_lpae_pgtable table;
	device dev = { 0 };
	const unsigned int prot = IOMMU_READ | IOMMU_WRITE | IOMMU_NOEXEC;
	const unsigned int flags[] = { IOMMU_PAGE_ONLY, IOMMU_MMIO, IOMMU_PRIV };
	const size_t large = BIT(30), block = BIT(21);
	int r = arm_lpae_pgtable_init(&table, &dev, 32, UINT64_C(0x0000ffffffffffff));

	if (r)
		return r;
	r = arm_lpae_map(&table, large, 2 * large, large, prot);
	if (!r)
		r = arm_lpae_map(&table, block, 0x20000000, block, prot);
	if (r)
		goto destroy;
	if ((table.root->entries[1] & 3) != ARM_LPAE_VALID ||
	    arm_lpae_iova_to_phys(&table, large + 12345) != 2 * large + 12345 ||
	    arm_lpae_iova_to_phys(&table, block + 12345) != 0x20000000 + 12345 ||
	    /* Level 1 and level 2 blocks match whole or from their middle. */
	    arm_lpae_mapping_matches(&table, large, 2 * large, large, prot) ||
	    arm_lpae_mapping_matches(&table, large + block, 2 * large + block, block, prot) ||
	    arm_lpae_mapping_matches(&table, block + PAGE_SIZE, 0x20000000 + PAGE_SIZE,
				     block - PAGE_SIZE, prot) ||
	    arm_lpae_mapping_matches(&table, large, 2 * large + PAGE_SIZE, PAGE_SIZE,
				     prot) != EEXIST ||
	    arm_lpae_mapping_matches(&table, block, 0x20000000, block,
				     IOMMU_READ | IOMMU_NOEXEC) != EEXIST ||
	    arm_lpae_mapping_matches(&table, block, 0x20000000, 2 * block, prot) != ENOENT ||
	    arm_lpae_unmap(&table, block + PAGE_SIZE, PAGE_SIZE) ||
	    arm_lpae_iova_to_phys(&table, block + PAGE_SIZE) != 0x20000000 + PAGE_SIZE ||
	    arm_lpae_map(&table, block - PAGE_SIZE, 0x11ff000, 2 * PAGE_SIZE, prot) != EEXIST ||
	    arm_lpae_iova_to_phys(&table, block - PAGE_SIZE) != UINT64_MAX ||
	    arm_lpae_unmap(&table, large, large) != large ||
	    arm_lpae_unmap(&table, block, block) != block) {
		r = EIO;
		goto destroy;
	}
	r = arm_lpae_map(&table, 2 * block, 0x30000000, PAGE_SIZE, prot);
	if (r)
		goto destroy;
	if (arm_lpae_unmap(&table, 2 * block, PAGE_SIZE) != PAGE_SIZE ||
	    arm_lpae_map(&table, 0, 0x10000000, 3 * block, prot) ||
	    arm_lpae_iova_to_phys(&table, 2 * block + 123) != 0x10000000 + 2 * block + 123 ||
	    /* From the middle of one block across the next into a third. */
	    arm_lpae_mapping_matches(&table, block / 2, 0x10000000 + block / 2, 2 * block, prot) ||
	    arm_lpae_mapping_matches(&table, block / 2, 0x10000000 + block / 2, 3 * block, prot) !=
		    ENOENT ||
	    arm_lpae_unmap(&table, 0, 3 * block) != 3 * block ||
	    arm_lpae_map(&table, 0, 0x10000000, block, prot | IOMMU_PAGE_ONLY) ||
	    arm_lpae_unmap(&table, 0, PAGE_SIZE) != PAGE_SIZE ||
	    arm_lpae_iova_to_phys(&table, PAGE_SIZE) != 0x10000000 + PAGE_SIZE ||
	    arm_lpae_unmap(&table, PAGE_SIZE, block - PAGE_SIZE) != block - PAGE_SIZE)
		r = EIO;
	if (r)
		goto destroy;
	for (unsigned int i = 0; i < ARRAY_SIZE(flags); i++) {
		uint64_t pte;

		arm_lpae_pgtable_destroy(&table);
		r = arm_lpae_pgtable_init(&table, &dev, 32, UINT64_C(0x0000ffffffffffff));
		if (r)
			return r;
		if (arm_lpae_map(&table, 0, 0x10000000, block, prot | flags[i])) {
			r = EIO;
			goto destroy;
		}
		if (i == 0) {
			if (arm_smmu_test_leaf(&table, 0, &pte) || !(pte & ARM_LPAE_AP_UNPRIV) ||
			    (pte & (7ULL << 2)) != ARM_LPAE_ATTR_NC)
				r = EIO;
		} else if (arm_smmu_test_leaf(&table, 0, &pte) != ENOENT) {
			r = EIO;
		}
		if (arm_lpae_unmap(&table, 0, block) != block)
			r = EIO;
		if (r)
			goto destroy;
	}
	r = arm_lpae_map(&table, block - PAGE_SIZE, 0x40000000,
			 2 * PAGE_SIZE, prot | IOMMU_PAGE_ONLY);
	if (r)
		goto destroy;
	if (arm_lpae_iova_to_phys(&table, block - 1) != 0x40000000 + PAGE_SIZE - 1 ||
	    arm_lpae_iova_to_phys(&table, block + 17) != 0x40000000 + PAGE_SIZE + 17 ||
	    arm_lpae_unmap(&table, block - PAGE_SIZE, PAGE_SIZE) != PAGE_SIZE ||
	    arm_lpae_iova_to_phys(&table, block - PAGE_SIZE) != UINT64_MAX ||
	    arm_lpae_iova_to_phys(&table, block) != 0x40000000 + PAGE_SIZE ||
	    arm_lpae_map(&table, block - PAGE_SIZE, 0x50000000, PAGE_SIZE, prot) ||
	    arm_lpae_iova_to_phys(&table, block - PAGE_SIZE) != 0x50000000 ||
	    arm_lpae_unmap(&table, block - PAGE_SIZE, 2 * PAGE_SIZE) != 2 * PAGE_SIZE)
		r = EIO;
destroy:
	arm_lpae_pgtable_destroy(&table);
	return r;
}

static __attribute__((noinline)) int arm_smmu_lifecycle_selftest(void)
{
	arm_lpae_pgtable table;
	device dev = { 0 };
	const uint64_t iova = 0x200000, page = ARM_LPAE_PAGE_SIZE, block = BIT(21);
	const unsigned int prot = IOMMU_READ | IOMMU_WRITE | IOMMU_NOEXEC;
	int r = arm_lpae_pgtable_init(&table, &dev, 32, UINT64_C(0x0000ffffffffffff));

	if (r)
		return r;
	errno = EDOM;
	if (arm_lpae_map(&table, iova + 1, 0x10000000, page, prot) != EINVAL ||
	    arm_lpae_map(&table, UINT64_C(1) << 32, 0x10000000, page, prot) != ERANGE ||
	    /* What map refuses never matches: permissions, overflow, IOVA and PA width. */
	    arm_lpae_mapping_matches(&table, iova, 0x10000000, page, 0) != EINVAL ||
	    arm_lpae_mapping_matches(&table, iova, 0x10000000, page, IOMMU_NOEXEC) != EINVAL ||
	    arm_lpae_mapping_matches(&table, iova, UINT64_MAX & ~(page - 1), 2 * page, prot) !=
		    ERANGE ||
	    arm_lpae_mapping_matches(&table, UINT64_C(1) << 32, 0x10000000, page, prot) != ERANGE ||
	    arm_lpae_mapping_matches(&table, iova, UINT64_C(1) << 48, page, prot) != ERANGE ||
	    errno != EDOM || table.lifecycle) {
		r = EIO;
		goto destroy;
	}
	arm_lpae_page *root = table.root;
	table.root = NULL;
	bool rejected = arm_lpae_map(&table, iova, 0x10000000, page, prot) == EINVAL &&
		arm_lpae_iova_to_phys(&table, iova) == UINT64_MAX && !table.lifecycle;
	table.root = root;
	if (!rejected) {
		r = EIO;
		goto destroy;
	}
	table.lifecycle = BIT(31);
	rejected = arm_lpae_map(&table, iova, 0x10000000, page, prot) == EINVAL &&
		arm_lpae_iova_to_phys(&table, iova) == UINT64_MAX && table.lifecycle == BIT(31);
	table.lifecycle = 0;
	if (!rejected) {
		r = EIO;
		goto destroy;
	}
	r = arm_lpae_map(&table, iova, 0x10000000, page, prot | IOMMU_PAGE_ONLY);
	if (!r && arm_lpae_iova_to_phys(&table, iova) != 0x10000000)
		r = EIO;
	if (!r && arm_lpae_unmap(&table, iova, page) != page)
		r = EIO;
	if (!r)
		r = arm_lpae_map(&table, iova, 0x40000000, block, prot);
	if (!r && arm_lpae_iova_to_phys(&table, iova + 1234) != 0x40000000 + 1234)
		r = EIO;
destroy:
	arm_lpae_pgtable_destroy(&table);
	if (!r && (table.root || table.pages || table.last_leaf ||
		arm_lpae_iova_to_phys(&table, iova) != UINT64_MAX ||
		arm_lpae_map(&table, iova, 0x10000000, page, prot) != EINVAL))
		r = EIO;
	if (!r) {
		r = arm_lpae_pgtable_init(&table, &dev, 32, UINT64_C(0x0000ffffffffffff));
		if (!r) {
			if (table.lifecycle || arm_lpae_map(&table, iova, 0x10000000, page, prot) ||
			    arm_lpae_iova_to_phys(&table, iova) != 0x10000000)
				r = EIO;
			arm_lpae_pgtable_destroy(&table);
		}
	}
	return r;
}

static __attribute__((noinline)) int arm_smmu_arm32_pgtable_selftest(void)
{
	arm_lpae_pgtable table;
	device dev = { 0 };
	uint64_t pa;
	int r;

	r = arm_lpae_pgtable_init_format(&table, &dev, 32U,
		UINT64_C(0xffffffffff), ARM_LPAE_FORMAT_ARM_32_LPAE_S1);
	if (r)
		return r;
	if (table.format != ARM_LPAE_FORMAT_ARM_32_LPAE_S1 ||
	    table.iova_bits != 32U || table.pa_mask != UINT64_C(0xffffffffff)) {
		r = EINVAL;
		goto out;
	}
	r = arm_lpae_map(&table, 0x200000U, 0x400000U, 0x200000U,
		IOMMU_READ | IOMMU_WRITE | IOMMU_PAGE_ONLY);
	if (r)
		goto out;
	pa = arm_lpae_iova_to_phys(&table, 0x3ff000U);
	if (pa != 0x5ff000U)
		r = EINVAL;
out:
	arm_lpae_pgtable_destroy(&table);
	return r;
}

static uint64_t arm_smmu_iova_test_translate(iommu_domain*core,uint64_t iova)
{
	arm_smmu_domain *domain = core->private;

	return arm_lpae_iova_to_phys(&domain->table, iova);
}

typedef struct arm_smmu_iova_test_span arm_smmu_iova_test_span;

struct arm_smmu_iova_test_span{
	uint64_t start,end;
};

static uint64_t arm_smmu_iova_test_span_translate(iommu_domain*core,uint64_t iova)
{
	arm_smmu_iova_test_span *span = core->private;

	return iova >= span->start && iova <= span->end ? 0 : UINT64_MAX;
}

static const iommu_ops arm_smmu_iova_test_ops = {
	.iova_to_phys = arm_smmu_iova_test_translate,
};

static const iommu_ops arm_smmu_iova_test_span_ops = {
	.iova_to_phys = arm_smmu_iova_test_span_translate,
};

static int arm_smmu_iova_selftest(void)
{
	const unsigned int prot = IOMMU_READ | IOMMU_WRITE | IOMMU_PAGE_ONLY;
	const uint64_t page = ARM_LPAE_PAGE_SIZE, long_run = 64 * page;
	const uint64_t last = UINT64_MAX - page + 1;
	iommu_provider provider = { .ops = &arm_smmu_iova_test_ops };
	iommu_domain edge = {
		.provider = &provider, .aperture_start = page,
		.aperture_end = UINT64_MAX,
	};
	arm_smmu_iova_test_span span = { 0 };
	arm_smmu_domain domain = { 0 };
	device dev = { 0 };
	uint64_t iova;
	int r;

	domain.core.provider = &provider;
	domain.core.private = &domain;
	domain.core.aperture_start = page;
	domain.core.aperture_end = 0x70fff;
	r = arm_lpae_pgtable_init(&domain.table, &dev, 32, UINT64_C(0x0000ffffffffffff));
	if (r)
		return r;
	for (unsigned int i = 0; i < 3; i++) {
		r = arm_lpae_map(&domain.table, page + i * 4 * page,
				 0x10000000 + i * page, page, prot);
		if (r)
			goto out;
	}
	r = arm_lpae_map(&domain.table, 0x20000, 0x20000000, long_run, prot);
	if (r)
		goto out;
	r = iommu_find_iova_domain(&domain.core, page, 0x70fff, 2 * page, &iova);
	if (r || iova != 0x2000) {
		r = EIO;
		goto out;
	}
	r = iommu_find_iova_domain(&domain.core, page, 0x70fff, 4 * page, &iova);
	if (r || iova != 0xa000) {
		r = EIO;
		goto out;
	}
	r = iommu_find_iova_domain(&domain.core, 0x20000, 0x70fff, 2 * page, &iova);
	if (r || iova != 0x60000) {
		r = EIO;
		goto out;
	}
	r = iommu_find_iova_domain(&domain.core, 0x70000, 0x70fff, page, &iova);
	if (r || iova != 0x70000) {
		r = EIO;
		goto out;
	}
	r = arm_lpae_map(&domain.table, 0x70000, 0x30000000, page, prot);
	if (!r)
		r = iommu_find_iova_domain(&domain.core, 0x70000, 0x70fff, page, &iova);
	if (r != ENOSPC)
		r = EIO;
	else
		r = 0;
	provider.ops = &arm_smmu_iova_test_span_ops;
	edge.private = &span;
	span.start = span.end = last;
	if (iommu_find_iova_domain(&edge, last, UINT64_MAX, page, &iova) != ENOSPC)
		r = EIO;
	span.start = span.end = last - page;
	if (iommu_find_iova_domain(&edge, last - page, UINT64_MAX, page, &iova) ||
	    iova != last)
		r = EIO;
	if (iommu_find_iova_domain(&edge, last - page, UINT64_MAX, 2 * page, &iova) != ENOSPC)
		r = EIO;
	span.start = 1;
	span.end = 0;
	if (iommu_find_iova_domain(&edge, last, UINT64_MAX, page, &iova) || iova != last)
		r = EIO;
out:
	arm_lpae_pgtable_destroy(&domain.table);
	return r;
}

static int walk_attributes(void){
	uint64_t data[128];
	fdt tree=data;
	device owner={0};
	arm_smmu_profile profile={0};
	arm_lpae_page root={.dma=0x12345000U};
	arm_smmu_hw*hw=zalloc(sizeof(*hw));
	arm_smmu_domain domain={.hw=hw,.table={.dev=&owner,.root=&root,.iova_bits=36U}};
	int error=EIO;
	if(!hw)return ENOMEM;
	*hw=(arm_smmu_hw){.dev=&owner,.profile=&profile,.size=0x4000U,
		.pgshift=12U,.numpage=2U,.num_context_banks=1U};
	hw->base=zalloc(hw->size);
	if(!hw->base){error=ENOMEM;goto out;}
	if(fdt_create_empty_tree(tree,sizeof(data))||fdt_add_subnode(tree,0,"mmu")<0)goto out;
	owner.of=(of_node){.fdt=&tree};
	for(unsigned version=0;version<2U;version++){
		profile.version=version?ARM_SMMU_V2:ARM_SMMU_V1;
		for(unsigned mode=0;mode<4U;mode++){
			int node=of_path_offset(tree,"/mmu");
			if(node<0)goto out;
			if(mode==1U&&fdt_setprop(tree,0,"dma-coherent",NULL,0))goto out;
			if(mode==2U){
				if(fdt_delprop(tree,0,"dma-coherent"))goto out;
				node=of_path_offset(tree,"/mmu");
				if(node<0||fdt_setprop(tree,node,"dma-coherent",NULL,0))goto out;
			}
			if(mode==3U&&fdt_delprop(tree,node,"dma-coherent"))goto out;
			owner.of.node=of_path_offset(tree,"/mmu");
			if(owner.of.node<0||smmu_program_context(&domain))goto out;
			uint32_t tcr=smmu_read(hw,smmu_context_base(hw,0)+SMMU_CB_TCR);
			uint32_t expected=version?28U|SMMU_TCR_EPD1:SMMU_TCR_EAE|SMMU_TCR_EPD1;
			if((tcr&0x3f00U)!=((mode==1U||mode==2U)?0x3500U:0x2000U)||
				(tcr&~0x3f00U)!=expected)goto out;
		}
	}
	error=0;
out:
	free(hw->base);
	free(hw);
	return error;
}
static int mmu500_prefetch(void){
	arm_smmu_profile profile={.version=ARM_SMMU_V2,.mmu500=true};
	arm_lpae_page root={.dma=0x100000U};
	arm_smmu_hw*hw=zalloc(sizeof(*hw));
	arm_smmu_domain domain={.hw=hw,.table={.root=&root,.iova_bits=32U}};
	int error=EIO;
	if(!hw)return ENOMEM;
	*hw=(arm_smmu_hw){.profile=&profile,.size=0x4000U,
		.pgshift=12U,.numpage=2U,.num_context_banks=2U};
	hw->base=zalloc(hw->size);
	if(!hw->base){error=ENOMEM;goto out;}
	smmu_write(hw,0x2000U+SMMU_CB_ACTLR,0x303U);
	smmu_write(hw,0x3000U+SMMU_CB_ACTLR,0x303U);
	if(smmu_program_context(&domain))goto out;
	if(smmu_read(hw,0x2000U+SMMU_CB_ACTLR)!=0x301U||
		smmu_read(hw,0x3000U+SMMU_CB_ACTLR)!=0x303U)goto out;
	profile.mmu500=false;
	smmu_write(hw,0x2000U+SMMU_CB_ACTLR,0x303U);
	if(smmu_program_context(&domain)||smmu_read(hw,0x2000U+SMMU_CB_ACTLR)!=0x303U)goto out;
	error=0;
out:
	free(hw->base);
	free(hw);
	return error;
}

/* Domain teardown disables owned banks and synchronizes the global TLB.
 * Start with translation enabled so that an omitted disable is visible. */
static int domain_registers(arm_smmu_hw*hw){
	hw->pgshift=12U;
	hw->numpage=2U;
	hw->size=(hw->numpage+hw->num_context_banks)<<hw->pgshift;
	hw->base=zalloc(hw->size);
	if(!hw->base)return ENOMEM;
	for(unsigned i=0;i<hw->num_context_banks;i++)
		smmu_write(hw,smmu_context_base(hw,i)+SMMU_CB_SCTLR,SMMU_SCTLR_M);
	return 0;
}

static bool domain_banks_released(arm_smmu_hw*hw){
	for(unsigned i=0;i<hw->num_context_banks;i++)
		if(hw->context_owned[i]||smmu_read(hw,smmu_context_base(hw,i)+SMMU_CB_SCTLR))
			return false;
	return true;
}

static int private_domains(void){
	arm_smmu_hw*hw=zalloc(sizeof(*hw));
	driver private_driver={.features={.private_iommu=true}};
	device owner={0},consumer={.driver=&private_driver};
	iommu_domain*a=NULL,*b=NULL,*shared=NULL,*other=NULL;
	int error=EIO;
	if(!hw)return ENOMEM;
	mutex_init(&hw->lock,"smmu-private-test");
	hw->dev=&owner,hw->num_context_banks=3U,hw->iova_bits=39U;
	hw->pa_mask=UINT64_C(0x0000ffffffffffff);
	if(domain_registers(hw)){error=ENOMEM;goto out;}
	iommu_provider provider={.private=hw};
	a=smmu_domain_alloc(&provider,&consumer,NULL,0);
	b=smmu_domain_alloc(&provider,&consumer,NULL,0);
	shared=smmu_domain_alloc(&provider,&owner,NULL,0);
	other=smmu_domain_alloc(&provider,&owner,NULL,0);
	if(!a||!b||!shared||shared!=other||a==b||a==shared||b==shared)goto out;
	arm_smmu_domain*da=a->private,*db=b->private;
	if(da->context_bank==db->context_bank||da->shared||db->shared)goto out;
	if(arm_lpae_map(&da->table,0x4000U,0x100000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE)||
		arm_lpae_map(&db->table,0x4000U,0x200000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE))goto out;
	if(arm_lpae_iova_to_phys(&da->table,0x4000U)!=0x100000U||
		arm_lpae_iova_to_phys(&db->table,0x4000U)!=0x200000U)goto out;
	error=0;
out:
	if(other)smmu_domain_free(other);
	if(shared)smmu_domain_free(shared);
	if(b)smmu_domain_free(b);
	if(a)smmu_domain_free(a);
	if(!error&&!domain_banks_released(hw))error=EIO;
	free(hw->base);
	free(hw);
	return error;
}

static int adreno_context_banks(void){
	uint64_t*storage=zalloc(1024U);
	fdt tree=storage;
	driver private_driver={.features={.private_iommu=true}};
	device owner={0},gpu={.driver=&private_driver},gmu={.driver=&private_driver};
	iommu_domain*a=NULL,*b=NULL,*c=NULL,*d=NULL;
	arm_smmu_hw*hw=zalloc(sizeof(*hw));
	int error=EIO,provider_node,gpu_node,gmu_node,r;
	if(!hw||!storage){free(hw);free(storage);return ENOMEM;}
	if((r=fdt_create_empty_tree(tree,1024U))){log_error("adreno SMMU fdt create %d",r);goto out;}
	if(fdt_add_subnode(tree,0,"smmu")<0||fdt_add_subnode(tree,0,"gpu")<0||
		fdt_add_subnode(tree,0,"gmu")<0){log_error("adreno SMMU fdt nodes");goto out;}
	r=fdt_setprop_string(tree,of_path_offset(tree,"/smmu"),"compatible","qcom,adreno-smmu")||
		fdt_setprop_string(tree,of_path_offset(tree,"/gpu"),"compatible","qcom,adreno")||
		fdt_setprop_string(tree,of_path_offset(tree,"/gmu"),"compatible","qcom,adreno-gmu");
	provider_node=of_path_offset(tree,"/smmu");
	gpu_node=of_path_offset(tree,"/gpu");
	gmu_node=of_path_offset(tree,"/gmu");
	r=r||provider_node<0||gpu_node<0||gmu_node<0?EINVAL:0;
	if(r){log_error("adreno SMMU fdt nodes %d/%d/%d: %d",provider_node,gpu_node,gmu_node,r);goto out;}
	owner.of=(of_node){.fdt=&tree,.node=provider_node};
	gpu.of=(of_node){.fdt=&tree,.node=gpu_node};
	gmu.of=(of_node){.fdt=&tree,.node=gmu_node};
	mutex_init(&hw->lock,"smmu-adreno-test");
	hw->dev=&owner,hw->num_context_banks=3U,hw->iova_bits=39U;
	hw->pa_mask=UINT64_C(0x0000ffffffffffff);
	if(domain_registers(hw)){error=ENOMEM;goto out;}
	iommu_provider provider={.private=hw};
	a=smmu_domain_alloc(&provider,&gmu,NULL,0);
	b=smmu_domain_alloc(&provider,&gpu,NULL,0);
	c=smmu_domain_alloc(&provider,&gmu,NULL,0);
	d=smmu_domain_alloc(&provider,&gpu,NULL,0);
	if(!a||!b||!c||d||((arm_smmu_domain*)b->private)->context_bank!=(0U)||
		((arm_smmu_domain*)a->private)->context_bank!=(1U)||
		((arm_smmu_domain*)c->private)->context_bank!=(2U))goto out;
	error=0;
out:
	if(d)smmu_domain_free(d);
	if(c)smmu_domain_free(c);
	if(b)smmu_domain_free(b);
	if(a)smmu_domain_free(a);
	if(!error&&!domain_banks_released(hw))error=EIO;
	free(hw->base);
	free(hw);
	free(storage);
	return error;
}

/*
 * After a kexec handover bank 0 is still on with the previous system's GPU
 * context. The GPU takes it back only when every firmware stream on it is
 * one of the GPU's own; a foreign stream there, or none at all, keeps it.
 */
static int gpu_context_reclaim(void){
	struct{
		arm_smmu_hw hw;
		arm_smmu_stream streams[2];
		uint32_t registers[4096];
		uint64_t storage[128];
	}*test=zalloc(sizeof(*test));
	driver private_driver={.features={.private_iommu=true}};
	device owner={0},gpu={.driver=&private_driver};
	iommu_fwspec spec={.args_count=1,.args={0x400U}};
	iommu_domain*domain=NULL;
	int error=EIO;
	if(!test)return ENOMEM;
	fdt tree=test->storage;
	if(fdt_create_empty_tree(tree,sizeof(test->storage))||fdt_add_subnode(tree,0,"smmu")<0||
		fdt_add_subnode(tree,0,"gpu")<0||
		fdt_setprop_string(tree,fdt_path_offset(tree,"/smmu"),"compatible","qcom,adreno-smmu")||
		fdt_setprop_string(tree,fdt_path_offset(tree,"/gpu"),"compatible","qcom,adreno"))goto out;
	owner.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/smmu")};
	gpu.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/gpu")};
	arm_smmu_hw*hw=&test->hw;
	iommu_provider provider={.private=hw};
	mutex_init(&hw->lock,"smmu-gpu-reclaim-test");
	hw->dev=&owner,hw->base=(void*)test->registers;
	hw->size=4U*PAGE_SIZE,hw->pgshift=12U,hw->numpage=2U,hw->num_context_banks=2U;
	hw->num_mapping_groups=2U,hw->streams=test->streams,hw->stream_match=true;
	hw->streamid_mask=0xffffU,hw->smr_mask_mask=0xffffU,hw->skip_init=true;
	hw->iova_bits=39U,hw->pa_mask=UINT64_C(0x0000ffffffffffff);
	smmu_write(hw,smmu_context_base(hw,0)+SMMU_CB_SCTLR,SMMU_SCTLR_M);
	/* left on, but no firmware stream says whose: kept */
	if((domain=smmu_domain_alloc(&provider,&gpu,&spec,1U)))goto out;
	/* the GPU's own stream and a foreign one, as the boot scan records them: kept */
	test->streams[0]=(arm_smmu_stream){.id=0x400U,.valid=true,.firmware=true,.context_bank=0};
	test->streams[1]=(arm_smmu_stream){.id=0x900U,.valid=true,.firmware=true,.context_bank=0};
	hw->context_owned[0]=true,hw->context_firmware[0]|=BIT(0);
	if((domain=smmu_domain_alloc(&provider,&gpu,&spec,1U)))goto out;
	/* only the GPU's own: taken back */
	test->streams[1].valid=false;
	domain=smmu_domain_alloc(&provider,&gpu,&spec,1U);
	if(!domain||((arm_smmu_domain*)domain->private)->context_bank!=0U||(hw->context_firmware[0]&BIT(0)))goto out;
	smmu_domain_free(domain);
	/* a bank this kernel's own domain holds is never taken */
	hw->context_owned[0]=true,hw->context_firmware[0]&=~BIT(0);
	if((domain=smmu_domain_alloc(&provider,&gpu,&spec,1U)))goto out;
	error=0;
out:
	if(domain)smmu_domain_free(domain);
	free(test);
	return error;
}

/*
 * The reclaimed bank is also the firmware stream's handoff context: attach
 * hands the domain over to it, and detach, a failed attach and free must
 * all leave bank 0 allocatable for the GPU's next probe.
 */
static int gpu_reclaim_attach(void){
	struct{
		arm_smmu_hw hw;
		arm_smmu_stream streams[2];
		uint32_t registers[4096];
		uint64_t storage[128];
	}*test=zalloc(sizeof(*test));
	arm_smmu_profile profile={.version=ARM_SMMU_V2};
	driver private_driver={.features={.private_iommu=true}};
	device owner={0},gpu={.driver=&private_driver};
	iommu_fwspec spec={.args_count=1,.args={0x400U}};
	iommu_fwspec two[2]={{.args_count=1,.args={0x400U}},{.args_count=1,.args={0x800U}}};
	iommu_domain*domain=NULL;
	bool attached=false;
	int error=EIO;
	if(!test)return ENOMEM;
	fdt tree=test->storage;
	if(fdt_create_empty_tree(tree,sizeof(test->storage))||fdt_add_subnode(tree,0,"smmu")<0||
		fdt_add_subnode(tree,0,"gpu")<0||
		fdt_setprop_string(tree,fdt_path_offset(tree,"/smmu"),"compatible","qcom,adreno-smmu")||
		fdt_setprop_string(tree,fdt_path_offset(tree,"/gpu"),"compatible","qcom,adreno"))goto out;
	owner.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/smmu")};
	gpu.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/gpu")};
	arm_smmu_hw*hw=&test->hw;
	*hw=(arm_smmu_hw){.dev=&owner,.profile=&profile,.base=(uint8_t*)test->registers,
		.size=4U*PAGE_SIZE,.pgshift=12U,.numpage=2U,.num_context_banks=2U,.num_mapping_groups=2U,
		.streams=test->streams,.stream_match=true,.streamid_mask=0xffffU,.smr_mask_mask=0xffffU,
		.skip_init=true,.iova_bits=39U,.pa_mask=UINT64_C(0x0000ffffffffffff),.configured=true};
	mutex_init(&hw->lock,"smmu-gpu-reclaim-attach-test");
	iommu_provider provider={.private=hw,.ops=&smmu_ops};
	for(unsigned round=0;round<3U;round++){
		/* the previous system left bank 0 on for the GPU's one stream */
		uint32_t sctlr=smmu_context_base(hw,0)+SMMU_CB_SCTLR;
		smmu_write(hw,sctlr,SMMU_SCTLR_M|SMMU_SCTLR_CFCFG);
		test->streams[0]=(arm_smmu_stream){.id=0x400U,.valid=true,.firmware=true,.context_bank=0};
		test->streams[1]=(arm_smmu_stream){.id=0x900U,.valid=true,.firmware=true,.context_bank=1};
		smmu_write_smr(hw,0,0x400U,0,true),smmu_write_smr(hw,1,0x900U,0,true);
		hw->context_owned[0]=true,hw->context_firmware[0]|=BIT(0);
		if(!(domain=smmu_ops.domain_alloc(&provider,&gpu,&spec,1U)))goto out;
		arm_smmu_domain*d=domain->private;
		if(d->context_bank!=0U||!d->owns_context||(hw->context_firmware[0]&BIT(0)))goto out;
		if(!round){
			/* Even after allocation, an unrelated stream prevents reuse. */
			test->streams[1].context_bank=0;
			int r=smmu_ops.attach_dev(domain,&gpu,&spec,1U);
			test->streams[1].context_bank=1;
			attached=!r;
			if(r!=EBUSY||smmu_read(hw,sctlr)!=(SMMU_SCTLR_M|SMMU_SCTLR_CFCFG))goto out;
		}
		if(round==2U){
			/* the second stream finds no mapping slot: attach rolls back */
			if(smmu_ops.attach_dev(domain,&gpu,two,2U)==0)goto out;
		}else{
			if(smmu_ops.attach_dev(domain,&gpu,&spec,1U))goto out;
			attached=true;
			if(!d->handoff_context||d->context_bank!=0U||!(smmu_read(hw,sctlr)&SMMU_SCTLR_CFCFG))goto out;
		}
		/* the domain still owns the bank it took back */
		if(!d->owns_context||!hw->context_owned[0])goto out;
		if(round==1U){
			/* detach alone leaves it held: the domain is still there */
			if(smmu_ops.detach_dev(domain,&gpu))goto out;
			attached=false;
			if(!hw->context_owned[0])goto out;
		}
		if(d->reclaimed)goto out;
		if(!attached){
			/* Retry both a rolled-back attach and an explicit detach. */
			if(smmu_ops.attach_dev(domain,&gpu,&spec,1U))goto out;
			attached=true;
			if(d->handoff_context||d->context_bank!=0U)goto out;
		}
		if(attached&&smmu_ops.detach_dev(domain,&gpu))goto out;
		attached=false;
		smmu_ops.domain_free(domain);
		domain=NULL;
		if(hw->context_owned[0]||(smmu_read(hw,smmu_context_base(hw,0)+SMMU_CB_SCTLR)&SMMU_SCTLR_M))goto out;
		/* and the retry is not turned away: bank 0 is allocatable */
		hw->streams[0].valid=false;
		if(!(domain=smmu_ops.domain_alloc(&provider,&gpu,&spec,1U)))goto out;
		if(((arm_smmu_domain*)domain->private)->context_bank!=0U)goto out;
		smmu_ops.domain_free(domain);
		domain=NULL;
		if(hw->context_owned[0])goto out;
	}
	error=0;
out:
	if(attached&&domain)(void)smmu_ops.detach_dev(domain,&gpu);
	if(domain)smmu_ops.domain_free(domain);
	free(test);
	return error;
}

static int display_domains(void){
	struct{
		arm_smmu_hw hw;
		device owner,unsecure,secure;
		uint64_t tree[128];
	}*test=zalloc(sizeof(*test));
	iommu_domain*a=NULL,*b=NULL,*shared=NULL;
	int error=EIO;
	if(!test)return ENOMEM;
	arm_smmu_hw*hw=&test->hw;
	fdt tree=test->tree;
	if(fdt_create_empty_tree(tree,sizeof(test->tree))||
		fdt_add_subnode(tree,0,"unsecure")<0||fdt_add_subnode(tree,0,"secure")<0||
		fdt_setprop_string(tree,of_path_offset(tree,"/unsecure"),"compatible","qcom,smmu_sde_unsec")||
		fdt_setprop_string(tree,of_path_offset(tree,"/secure"),"compatible","qcom,smmu_sde_sec"))goto out;
	test->unsecure.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/unsecure")};
	test->secure.of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/secure")};
	mutex_init(&hw->lock,"smmu-display-test");
	hw->dev=&test->owner,hw->num_context_banks=3U,hw->iova_bits=39U;
	hw->pa_mask=UINT64_C(0x0000ffffffffffff);
	if(domain_registers(hw)){error=ENOMEM;goto out;}
	iommu_provider provider={.private=hw};
	a=smmu_domain_alloc(&provider,&test->unsecure,NULL,0);
	b=smmu_domain_alloc(&provider,&test->secure,NULL,0);
	shared=smmu_domain_alloc(&provider,&test->owner,NULL,0);
	if(!a||!b||!shared||a==b||a==shared||b==shared)goto out;
	arm_smmu_domain*da=a->private,*db=b->private;
	if(da->shared||db->shared||da->context_bank==db->context_bank||
		arm_lpae_map(&da->table,0x4000U,0x100000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE)||
		arm_lpae_map(&db->table,0x4000U,0x200000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE)||
		arm_lpae_iova_to_phys(&da->table,0x4000U)!=0x100000U||
		arm_lpae_iova_to_phys(&db->table,0x4000U)!=0x200000U)goto out;
	error=0;
out:
	if(shared)smmu_domain_free(shared);
	if(b)smmu_domain_free(b);
	if(a)smmu_domain_free(a);
	if(!error&&!domain_banks_released(hw))error=EIO;
	free(hw->base);
	free(test);
	return error;
}

/*
 * What a previous system left: one stream nobody attached and its bank, one
 * in bypass, one a device here attached, and the boot display's own.
 */
static int previous_drop(void){
	struct{
		device owner;
		arm_smmu_profile profile;
		arm_smmu_hw hw;
		arm_smmu_stream streams[5];
		uint32_t registers[8192];
	}*test=zalloc(sizeof(*test));
	int error=EIO;
	if(!test)return ENOMEM;
	arm_smmu_hw*hw=&test->hw;
	iommu_provider provider={.private=hw};
	mutex_init(&hw->lock,"smmu-previous-drop-test");
	hw->dev=&test->owner,hw->profile=&test->profile,hw->base=(void*)test->registers;
	hw->size=sizeof(test->registers),hw->pgshift=12U,hw->numpage=2U,hw->num_context_banks=3U;
	hw->num_mapping_groups=5U,hw->streams=test->streams,hw->stream_match=true;
	hw->streamid_mask=0x7fffU,hw->smr_mask_mask=0x7fffU;
	hw->skip_init=hw->previous_system=hw->configured=true;
	test->streams[0]=(arm_smmu_stream){.id=0x40U,.valid=true,.firmware=true,.boot_preserved=true};
	test->streams[1]=(arm_smmu_stream){.id=0x60U,.valid=true,.refs=1U,.context_bank=1U};
	test->streams[2]=(arm_smmu_stream){.id=0x800U,.valid=true,.firmware=true,.boot_preserved=true,.boot_declared=true,.context_bank=2U};
	test->streams[3]=(arm_smmu_stream){.id=0x4e0U,.valid=true,.boot_preserved=true};
	for(unsigned slot=0;slot<4U;slot++){
		smmu_write(hw,SMMU_GR0_SMR(slot),SMMU_SMR_VALID|test->streams[slot].id);
		smmu_write(hw,SMMU_GR0_S2CR(slot),slot==3U?SMMU_S2CR_TYPE_BYPASS:slot);
	}
	for(unsigned cb=0;cb<3U;cb++)smmu_write(hw,smmu_context_base(hw,cb)+SMMU_CB_SCTLR,SMMU_SCTLR_M);
	hw->context_previous[0]=hw->context_firmware[0]=BIT(0)|BIT(2);
	hw->context_owned[0]=hw->context_owned[1]=hw->context_owned[2]=true;
	smmu_write(hw,SMMU_GR0_SCR0,SMMU_SCR0_USFCFG);
	/* The boot display stays, so nothing goes. */
	if(smmu_drop_previous(&provider,true)!=EBUSY||smmu_drop_previous(&provider,false)!=EBUSY)goto out;
	for(unsigned slot=0;slot<4U;slot++)
		if(!test->streams[slot].valid||smmu_read(hw,SMMU_GR0_SMR(slot))!=(SMMU_SMR_VALID|test->streams[slot].id)||
			smmu_read(hw,SMMU_GR0_S2CR(slot))!=(slot==3U?SMMU_S2CR_TYPE_BYPASS:slot))goto out;
	/* Its driver attached: the bank is no longer the previous system's. Untranslated, that says little. */
	test->streams[2].firmware=test->streams[2].boot_preserved=false,test->streams[2].refs=1U;
	test->streams[2].adopted=test->streams[2].direct=true;
	hw->context_previous[0]=hw->context_firmware[0]=BIT(0);
	if(smmu_drop_previous(&provider,false)!=EBUSY||!test->streams[0].valid)goto out;
	test->streams[2].direct=false;
	if(smmu_drop_previous(&provider,true)||!test->streams[0].valid||smmu_drop_previous(&provider,false))goto out;
	for(unsigned slot=0;slot<4U;slot+=3U)
		if(test->streams[slot].valid||smmu_read(hw,SMMU_GR0_SMR(slot))&SMMU_SMR_VALID||
			(smmu_read(hw,SMMU_GR0_S2CR(slot))&SMMU_S2CR_TYPE_MASK)!=SMMU_S2CR_TYPE_FAULT)goto out;
	if(smmu_read(hw,smmu_context_base(hw,0)+SMMU_CB_SCTLR)||hw->context_owned[0]||hw->context_previous[0])goto out;
	for(unsigned slot=1;slot<3U;slot++)
		if(!test->streams[slot].valid||smmu_read(hw,SMMU_GR0_SMR(slot))!=(SMMU_SMR_VALID|test->streams[slot].id)||
			smmu_read(hw,SMMU_GR0_S2CR(slot))!=slot||
			smmu_read(hw,smmu_context_base(hw,slot)+SMMU_CB_SCTLR)!=SMMU_SCTLR_M)goto out;
	/* A driver that comes later attaches one of the streams that were cut. */
	arm_smmu_domain late={.hw=hw};
	iommu_fwspec spec={.args_count=1,.args={0x40U}};
	unsigned slot=UINT_MAX;
	if(smmu_get_stream(&late,&spec,&slot)||slot>=hw->num_mapping_groups||slot==1U||slot==2U||
		smmu_read(hw,SMMU_GR0_SMR(slot))!=(SMMU_SMR_VALID|0x40U)||
		smmu_read(hw,SMMU_GR0_S2CR(slot))&(SMMU_S2CR_TYPE_MASK|SMMU_S2CR_CBNDX_MASK)||
		smmu_drop_previous(&provider,false)||!test->streams[slot].valid)goto out;
	/* Unmatched streams that pass are no better than a stream left on. */
	smmu_write(hw,SMMU_GR0_SCR0,0);
	if(!smmu_drop_previous(&provider,false))goto out;
	smmu_write(hw,SMMU_GR0_SCR0,SMMU_SCR0_USFCFG);
	/* No previous system, but an untranslated stream from the firmware that nobody attached. */
	hw->previous_system=false;
	test->streams[4]=(arm_smmu_stream){.id=0x500U,.valid=true,.boot_preserved=true};
	if(smmu_drop_previous(&provider,false)!=EBUSY||!test->streams[4].valid)goto out;
	error=0;
out:
	free(test);
	return error;
}

/*
 * A display stream an earlier kernel left: the query says whether it still
 * reads through that kernel's tables, which the next attach replaces.
 */
static int firmware_translation(void){
	struct{
		arm_smmu_hw hw;
		arm_smmu_stream streams[3];
		uint32_t registers[4096];
	}*test=zalloc(sizeof(*test));
	iommu_fwspec display={.args_count=1,.args={0x800U}},other={.args_count=1,.args={0x900U}},
		unmapped={.args_count=1,.args={0xa00U}};
	bool translates=true;
	int error=EIO;
	if(!test)return ENOMEM;
	arm_smmu_hw*hw=&test->hw;
	iommu_provider provider={.private=hw};
	mutex_init(&hw->lock,"smmu-firmware-translation-test");
	hw->base=(void*)test->registers;
	hw->size=4U*PAGE_SIZE,hw->pgshift=12U,hw->numpage=2U,hw->num_context_banks=2U;
	hw->num_mapping_groups=3U,hw->streams=test->streams,hw->stream_match=true;
	hw->streamid_mask=0xffffU,hw->smr_mask_mask=0xffffU,hw->skip_init=true;
	test->streams[0]=(arm_smmu_stream){.id=0x800U,.valid=true,.firmware=true,.context_bank=1U};
	/* another firmware stream translating through the same bank */
	test->streams[1]=(arm_smmu_stream){.id=0x900U,.valid=true,.firmware=true,.context_bank=1U};
	hw->context_owned[1]=true;
	uint32_t sctlr=smmu_context_base(hw,1U)+SMMU_CB_SCTLR;
	smmu_write(hw,sctlr,SMMU_SCTLR_M);
	if(smmu_firmware_translates(&provider,&display,1U,&translates)||!translates)goto out;
	/* MMU off: the stream bypasses, as a firmware scanout through bypass. */
	smmu_write(hw,sctlr,0);
	if(smmu_firmware_translates(&provider,&display,1U,&translates)||translates)goto out;
	/* Its own S2CR bypasses, whatever its bank does for the other stream. */
	smmu_write(hw,sctlr,SMMU_SCTLR_M);
	test->streams[0].saved_s2cr=SMMU_S2CR_TYPE_BYPASS|1U;
	if(smmu_firmware_translates(&provider,&display,1U,&translates)||translates)goto out;
	test->streams[0].saved_s2cr=SMMU_S2CR_TYPE_FAULT|1U;
	if(smmu_firmware_translates(&provider,&display,1U,&translates)||translates)goto out;
	if(smmu_firmware_translates(&provider,&other,1U,&translates)||!translates)goto out;
	test->streams[0].saved_s2cr=1U;
	/* A stream the firmware never mapped, or no takeover at all. */
	if(smmu_firmware_translates(&provider,&unmapped,1U,&translates)||translates)goto out;
	hw->skip_init=false;
	if(smmu_firmware_translates(&provider,&display,1U,&translates)||translates)goto out;
	error=0;
out:
	free(test);
	return error;
}

#if defined(__aarch64__)&&defined(CONFIG_MM_SELFTEST)
/* One range of 4 pages at base; bit n set: the old system marked page n. */
static int mark_pages(uint8_t blob[41],uintn_t base,uint8_t marked){
	const uint32_t words[]={MM_UNUSABLE_MAGIC,MM_UNUSABLE_VERSION,PAGE_SIZE,1U,0U,0U,
		(uint32_t)(base>>32),(uint32_t)base,0U,4U};
	static const uint8_t zero[4];
	uint32_t crc;
	for(unsigned i=0;i<ARRAY_SIZE(words);i++)for(unsigned b=0;b<4U;b++)blob[i*4U+b]=(uint8_t)(words[i]>>(24U-b*8U));
	blob[40]=marked;
	crc=crc32_update(crc32_update(0,blob,16),zero,4);
	crc=crc32_update(crc,blob+20,21);
	for(unsigned b=0;b<4U;b++)blob[16+b]=(uint8_t)(crc>>(24U-b*8U));
	return mm_unusable_test_set(blob,41);
}

/* A bank with three levels of tables, of which the previous system had freed none, or one of any level. */
static int previous_fence(void){
	struct{
		device owner;
		arm_smmu_profile profile;
		arm_smmu_hw hw;
		uint32_t registers[4096];
		uint8_t blob[41];
	}*test;
	const uint8_t marks[]={0x07U,0x06U,0x05U,0x03U};
	uint64_t*tables;
	int error=EIO;
	if(mm_unusable_active())return 0;
	test=zalloc(sizeof(*test));
	tables=mm_mem_alloc_align(PAGE_SIZE,4U*PAGE_SIZE);
	if(!test||!tables){
		error=ENOMEM;
		goto out;
	}
	const size_t words=PAGE_SIZE/sizeof(*tables);
	uintn_t base=mm_virt_to_phys((uintn_t)tables);
	arm_smmu_hw*hw=&test->hw;
	memzero(tables,4U*PAGE_SIZE);
	tables[2]=(base+PAGE_SIZE)|3U;
	tables[words+511U]=(base+2U*PAGE_SIZE)|3U;
	/* a block, and past the 4 entries a 32 bit root has: neither is a table */
	tables[words+1U]=(base+3U*PAGE_SIZE)|1U;
	tables[4]=(base+3U*PAGE_SIZE)|3U;
	cache_wb_inv_data(tables,4U*PAGE_SIZE);
	hw->dev=&test->owner,hw->profile=&test->profile,hw->base=(void*)test->registers;
	hw->size=sizeof(test->registers),hw->pgshift=12U,hw->numpage=2U,hw->num_context_banks=2U;
	hw->context_previous[0]=BIT(0);
	uint32_t cb=smmu_context_base(hw,0),other=smmu_context_base(hw,1U);
	/* and with every table marked: 64 KiB pages, an AArch32 bank in the long and the short format, an address past 48 bits */
	enum{ALL_MARKED,PAGES_64K=ARRAY_SIZE(marks),LONG32,SHORT32,FAR,CASES};
	for(unsigned i=0;i<CASES;i++){
		uint32_t tcr=32U|SMMU_TCR_EPD1|(i==PAGES_64K?BIT(14):0U)|(i==LONG32?SMMU_TCR_EAE:0U);
		uint32_t want=tcr|(i==ALL_MARKED?0U:i==SHORT32?BIT(4)|BIT(5):SMMU_TCR_EPD0);
		if(i==FAR){
			tables[2]|=UINT64_C(1)<<50;
			cache_wb_inv_data(tables,PAGE_SIZE);
		}
		smmu_write(hw,smmu_gr1_base(hw)+SMMU_GR1_CBA2R(0),i==LONG32||i==SHORT32?0U:SMMU_CBA2R_VA64);
		smmu_write(hw,cb+SMMU_CB_TTBR0,(uint32_t)base);
		smmu_write(hw,cb+SMMU_CB_TTBR0+4U,(uint32_t)(base>>32));
		smmu_write(hw,cb+SMMU_CB_TCR,tcr);
		smmu_write(hw,other+SMMU_CB_TCR,32U|SMMU_TCR_EPD1);
		if(mark_pages(test->blob,base,i<ARRAY_SIZE(marks)?marks[i]:marks[0])||smmu_fence_previous_tables(hw)||
			smmu_read(hw,cb+SMMU_CB_TCR)!=want||smmu_read(hw,other+SMMU_CB_TCR)!=(32U|SMMU_TCR_EPD1)){
			log_error("fence case %u: TCR %#x, not %#x",i,smmu_read(hw,cb+SMMU_CB_TCR),want);
			goto out;
		}
	}
	error=0;
out:
	(void)mm_unusable_test_set(NULL,0);
	free(tables);
	free(test);
	return error;
}
#else
static int previous_fence(void){
	return 0;
}
#endif

typedef struct smmu_actlr_fixture{
	arm_smmu_hw hw;
	device owner,consumer;
	uint64_t tree[256];
	uint32_t registers[4096];
}smmu_actlr_fixture;

static void actlr_nodes(smmu_actlr_fixture*test,fdt*tree){
	test->owner.of=(of_node){.fdt=tree,.node=of_path_offset(*tree,"/smmu")};
	test->consumer.of=(of_node){.fdt=tree,.node=of_path_offset(*tree,"/consumer")};
}

static __attribute__((noinline)) int qcom_context_policy(void){
	static const arm_smmu_client_actlr clients[]={
		{"qcom,adreno",0x303U},
		{"qcom,adreno-gmu",0x303U},
		{"qcom,adreno-gmu-830.1",0x303U},
		{"qcom,adreno-smmu",0x303U},
		{"qcom,fastrpc-compute-cb",0x303U},
		{"qcom,glymur-mdss",0x1U},
		{"qcom,qcm2290-mdss",0x103U},
		{"qcom,sa8775p-mdss",0x1U},
		{"qcom,sc7280-mdss",0x103U},
		{"qcom,sc7280-venus",0x103U},
		{"qcom,sc8180x-mdss",0x103U},
		{"qcom,sc8280xp-iris",0x103U},
		{"qcom,sc8280xp-mdss",0x103U},
		{"qcom,sm6115-mdss",0x103U},
		{"qcom,sm6125-mdss",0x103U},
		{"qcom,sm6350-mdss",0x103U},
		{"qcom,sm8150-mdss",0x103U},
		{"qcom,sm8250-mdss",0x103U},
		{"qcom,sm8350-mdss",0x103U},
		{"qcom,sm8450-mdss",0x1U},
		{"qcom,sm8550-mdss",0x1U},
		{"qcom,sm8650-mdss",0x1U},
		{"qcom,sm8750-mdss",0x1U},
		{"qcom,x1e80100-mdss",0x1U},
		{"qcom,kgsl-3d0",0x303U},
		{"qcom,gen8-gmu",0x303U},
	};
	arm_smmu_profile profile=arm_smmu_profile_qcom_500;
	driver private_driver={.features={.private_iommu=true}};
	smmu_actlr_fixture*test=zalloc(sizeof(*test));
	iommu_domain*core=NULL,*other=NULL;
	arm_smmu_domain*domain;
	iommu_fwspec spec={.args_count=1U,.args={5U}};
	fdt32_t rules[]={cpu_to_fdt32(0U),cpu_to_fdt32(0x3ffU),cpu_to_fdt32(0x32bU),
		cpu_to_fdt32(5U),cpu_to_fdt32(0U),cpu_to_fdt32(0x303U)};
	fdt tree;
	int error=EIO;
	if(!test)return ENOMEM;
	tree=test->tree;
	arm_smmu_hw*hw=&test->hw;
	if(fdt_create_empty_tree(tree,sizeof(test->tree))||fdt_add_subnode(tree,0,"smmu")<0||
		fdt_add_subnode(tree,0,"consumer")<0)goto out;
	if(fdt_setprop_string(tree,of_path_offset(tree,"/smmu"),"compatible","qcom,adreno-smmu"))goto out;
	actlr_nodes(test,&tree);
	mutex_init(&hw->lock,"smmu-actlr-test");
	hw->dev=&test->owner,hw->profile=&profile,hw->base=(uint8_t*)test->registers;
	hw->size=sizeof(test->registers),hw->pgshift=12U,hw->numpage=2U;
	hw->num_context_banks=2U,hw->iova_bits=39U,hw->pa_mask=UINT64_C(0x0000ffffffffffff);
	iommu_provider provider={.private=hw};
	test->consumer.driver=&private_driver;
	for(unsigned i=0;i<ARRAY_SIZE(clients);i++){
		spec.args[0]=(i&1U)?5U:0U;
		if(fdt_setprop_string(tree,test->consumer.of.node,"compatible",clients[i].compatible))goto out;
		actlr_nodes(test,&tree);
		if(!smmu_qcom_private_context(hw,&test->consumer))goto out;
		if(!(core=smmu_domain_alloc(&provider,&test->consumer,NULL,0)))goto out;
		domain=core->private;
		uint32_t cb=smmu_context_base(hw,domain->context_bank);
		unsigned other_bank=domain->context_bank^1U;
		smmu_write(hw,smmu_context_base(hw,other_bank)+SMMU_CB_ACTLR,0xabcdefU);
		if(smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)||!domain->has_actlr||
			domain->actlr!=clients[i].value||smmu_program_context(domain)||
			smmu_read(hw,cb+SMMU_CB_ACTLR)!=(clients[i].value&~SMMU_MMU500_ACTLR_CPRE)||
			smmu_read(hw,smmu_context_base(hw,other_bank)+SMMU_CB_ACTLR)!=0xabcdefU)goto out;
		smmu_domain_free(core),core=NULL;
	}
	if(fdt_setprop_string(tree,test->owner.of.node,"compatible","qcom,smmu-500")||
		fdt_setprop(tree,of_path_offset(tree,"/smmu"),"qcom,actlr",rules,3U*sizeof(*rules))||
		fdt_setprop_string(tree,of_path_offset(tree,"/consumer"),"compatible","qcom,adreno-gmu"))goto out;
	actlr_nodes(test,&tree);
	test->consumer.driver=NULL;
	if(smmu_qcom_parse_actlr(hw))goto out;
	core=smmu_domain_alloc(&provider,&test->consumer,NULL,0);
	other=smmu_domain_alloc(&provider,&test->consumer,NULL,0);
	if(!core||!other||core==other)goto out;
	domain=core->private;
	if(domain->shared||((arm_smmu_domain*)other->private)->shared)goto out;
	uint32_t cb=smmu_context_base(hw,domain->context_bank);
	if(smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)||!domain->has_actlr||
		domain->actlr!=0x32bU||smmu_program_context(domain)||
		smmu_read(hw,cb+SMMU_CB_ACTLR)!=0x329U)goto out;
	domain->attach_refs=1U;
	uint32_t saved=domain->actlr;
	if(fdt_setprop_string(tree,test->consumer.of.node,"compatible","qcom,adreno-gmu"))goto out;
	actlr_nodes(test,&tree);
	spec.args[0]=0x400U;
	if(smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)!=EINVAL||
		domain->actlr!=saved||smmu_read(hw,cb+SMMU_CB_ACTLR)!=0x329U)goto out;
	domain->attach_refs=0;
	spec.args[0]=5U,spec.args_count=2U,spec.args[1]=0x7ffU;
	if(fdt_setprop_string(tree,test->consumer.of.node,"compatible","test,unconfigured"))goto out;
	actlr_nodes(test,&tree);
	if(smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)||domain->has_actlr)goto out;
	spec.args[1]=0;
	smmu_qcom_release_actlr(hw);
	if(fdt_setprop(tree,test->owner.of.node,"qcom,actlr",rules,sizeof(rules)))goto out;
	actlr_nodes(test,&tree);
	if(smmu_qcom_parse_actlr(hw)||smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)!=EINVAL||
		domain->has_actlr||smmu_read(hw,cb+SMMU_CB_ACTLR)!=0x329U)goto out;
	smmu_qcom_release_actlr(hw);
	if(fdt_setprop(tree,test->owner.of.node,"qcom,actlr",rules,2U*sizeof(*rules)))goto out;
	actlr_nodes(test,&tree);
	if(smmu_qcom_parse_actlr(hw)!=EINVAL||hw->actlr_defs||hw->actlr_count)goto out;
	rules[0]=cpu_to_fdt32(0x10000U);
	if(fdt_setprop(tree,test->owner.of.node,"qcom,actlr",rules,3U*sizeof(*rules)))goto out;
	actlr_nodes(test,&tree);
	if(smmu_qcom_parse_actlr(hw)!=EINVAL||hw->actlr_defs||hw->actlr_count)goto out;
	rules[0]=cpu_to_fdt32(0U),rules[2]=cpu_to_fdt32(0U);
	if(fdt_setprop(tree,test->owner.of.node,"qcom,actlr",rules,3U*sizeof(*rules)))goto out;
	actlr_nodes(test,&tree);
	if(smmu_qcom_parse_actlr(hw)||smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)||
		!domain->has_actlr||domain->actlr||smmu_program_context(domain)||
		smmu_read(hw,cb+SMMU_CB_ACTLR))goto out;
	smmu_qcom_release_actlr(hw);
	if(fdt_setprop_string(tree,of_path_offset(tree,"/consumer"),"compatible","qcom,adreno-gmu"))goto out;
	actlr_nodes(test,&tree);
	profile.qcom=false;
	domain->has_actlr=false;
	if(smmu_qcom_parse_actlr(hw)||hw->actlr_defs||smmu_qcom_private_context(hw,&test->consumer)||
		smmu_qcom_select_actlr(domain,&test->consumer,&spec,1U)||domain->has_actlr)goto out;
	error=0;
out:
	if(core)((arm_smmu_domain*)core->private)->attach_refs=0;
	if(other)smmu_domain_free(other);
	if(core)smmu_domain_free(core);
	smmu_qcom_release_actlr(&test->hw);
	free(test);
	return error;
}

static int attach_before_tbu(void){
	arm_smmu_profile profile={.version=ARM_SMMU_V2,.qcom=true,.mmu500=true};
	smmu_actlr_fixture*test=zalloc(sizeof(*test));
	arm_smmu_stream stream={0};
	arm_smmu_domain*domain;
	iommu_fwspec spec={.args_count=1U,.args={0x1405U}};
	iommu_domain*core=NULL;
	iommu_domain*group=NULL,*isolated=NULL;
	device alias={.dma_requester_valid=true},separate={.dma_requester_valid=true};
	iommu_fwspec distinct={.args_count=1U,.args={0x1406U}};
	fdt32_t range[]={cpu_to_fdt32(0x1400U),cpu_to_fdt32(0x400U)};
	bool attached=false,group_attached=false;
	int node,error=EIO;
	if(!test)return ENOMEM;
	fdt tree=test->tree;
	if(fdt_create_empty_tree(tree,sizeof(test->tree))||fdt_add_subnode(tree,0,"smmu")<0||
		fdt_add_subnode(tree,0,"consumer")<0)goto out;
	node=of_path_offset(tree,"/smmu");
	if(fdt_add_subnode(tree,node,"tbu")<0)goto out;
	node=of_path_offset(tree,"/smmu/tbu");
	if(fdt_setprop_string(tree,node,"compatible","qcom,qtb500")||
		fdt_setprop(tree,node,"qcom,stream-id-range",range,sizeof(range)))goto out;
	actlr_nodes(test,&tree);
	arm_smmu_hw*hw=&test->hw;
	*hw=(arm_smmu_hw){.dev=&test->owner,.profile=&profile,.base=(uint8_t*)test->registers,
		.size=sizeof(test->registers),.pgshift=12U,.numpage=2U,.num_context_banks=2U,
		.num_mapping_groups=1U,.streamid_mask=UINT16_MAX,.stream_match=true,.streams=&stream,
		.iova_bits=39U,.pa_mask=UINT64_C(0x0000ffffffffffff),.configured=true};
	mutex_init(&hw->lock,"smmu-attach-test");
	iommu_provider provider={.private=hw,.ops=&smmu_ops};
	test->consumer.dma_requester_valid=true;
	if(!(core=smmu_ops.domain_alloc(&provider,&test->consumer,&spec,1U)))goto out;
	if(smmu_ops.attach_dev(core,&test->consumer,&spec,1U))goto out;
	attached=true;
	if(!stream.refs||!hw->context_active[stream.context_bank])goto out;
	domain=core->private;
	group=smmu_ops.domain_alloc(&provider,&alias,&spec,1U);
	if(group!=core||domain->allocation_refs!=2U)goto out;
	if(smmu_ops.attach_dev(group,&alias,&spec,1U))goto out;
	group_attached=true;
	if(stream.refs!=2U||domain->attach_refs!=2U)goto out;
	isolated=smmu_ops.domain_alloc(&provider,&separate,&distinct,1U);
	if(!isolated||isolated==core)goto out;
	smmu_ops.domain_free(isolated);
	isolated=NULL;
	if(smmu_ops.detach_dev(group,&alias))goto out;
	group_attached=false;
	smmu_ops.domain_free(group);
	group=NULL;
	if(stream.refs!=1U||domain->attach_refs!=1U||domain->allocation_refs!=1U)goto out;
	if(smmu_ops.map(core,0x4000U,0x100000U,2U*PAGE_SIZE,
		IOMMU_READ|IOMMU_WRITE)||
		arm_lpae_unmap(&domain->table,0x4000U,PAGE_SIZE)!=PAGE_SIZE)goto out;
	domain->unmap_iova=0x4000U;
	domain->unmap_size=2U*PAGE_SIZE;
	domain->unmap_done=PAGE_SIZE;
	if(smmu_ops.unmap(core,0x5000U,PAGE_SIZE)!=PAGE_SIZE||
		domain->unmap_done||
		smmu_ops.iova_to_phys(core,0x4000U)!=UINT64_MAX||
		smmu_ops.iova_to_phys(core,0x5000U)!=UINT64_MAX)goto out;
	if(smmu_ops.detach_dev(core,&test->consumer))goto out;
	attached=false;
	if(stream.refs||hw->attachments||hw->context_active[stream.context_bank])goto out;
	error=0;
out:
	if(group_attached)(void)smmu_ops.detach_dev(group,&alias);
	if(group)smmu_ops.domain_free(group);
	if(isolated)smmu_ops.domain_free(isolated);
	if(attached)(void)smmu_ops.detach_dev(core,&test->consumer);
	if(core)smmu_ops.domain_free(core);
	free(test);
	return error;
}

typedef struct smmu_fault_fixture{
	arm_smmu_hw hw;
	device dev;
	uint64_t registers[3*PAGE_SIZE/sizeof(uint64_t)];
	work_struct blocker;
	completion entered,release;
}smmu_fault_fixture;

static void smmu_fault_blocker(work_struct*work){
	smmu_fault_fixture*f=container_of_work(work,smmu_fault_fixture,blocker);
	complete(&f->entered);
	(void)selftest_wait_completion(&f->release);
}

static int smmu_fault_selftest(void){
	smmu_fault_fixture*f=zalloc(sizeof(*f));
	const arm_smmu_profile profile={.version=ARM_SMMU_V2};
	unsigned passed=0,failed=0;
	#define fault_check(c) do{if(c)passed++;else{failed++;log_error("FAIL: fault worker: %s",#c);}}while(0)
	if(!f)return ENOMEM;
	workqueue*queue=alloc_ordered_workqueue("smmu-fault-test",WQ_HIGHPRI);
	if(!queue){free(f);return ENOMEM;}
	f->hw=(arm_smmu_hw){.dev=&f->dev,.profile=&profile,.base=(void*)f->registers,
		.size=sizeof(f->registers),.num_context_banks=1,.pgshift=12,.numpage=2};
	strlcpy(f->dev.id,"smmu-fault-test",sizeof(f->dev.id));
	f->hw.context_active[0]=true;
	smmu_fault_init(&f->hw);
	f->hw.fault_queue=queue;
	INIT_WORK(&f->blocker,smmu_fault_blocker);
	completion_init(&f->entered,"smmu-fault-enter");
	completion_init(&f->release,"smmu-fault-release");
	fault_check(queue_work(queue,&f->blocker));
	fault_check(!selftest_wait_completion(&f->entered));
	uint32_t cb=smmu_context_base(&f->hw,0);
	smmu_write(&f->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE);
	smmu_write(&f->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
	mmio_write64(f->hw.base+cb+SMMU_CB_FAR,UINT64_C(0x12345000));
	for(unsigned i=0;i<32;i++){
		uintn_t flags=irq_save();
		bool handled=smmu_fault_irq(0,&f->hw);
		irq_restore(flags);
		fault_check(handled);
	}
	fault_check(f->hw.fault_count==8&&f->hw.fault_dropped==24);
	fault_check(f->hw.faults[0].far==UINT64_C(0x12345000));
	fault_check(!(smmu_read(&f->hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFIE));
	fault_check(smmu_read(&f->hw,cb+SMMU_CB_RESUME)==SMMU_RESUME_TERMINATE);
	complete(&f->release);
	flush_workqueue(queue);
	fault_check(!f->hw.fault_count&&!f->hw.fault_dropped);
	fault_check(smmu_read(&f->hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFIE);
	completion_reinit(&f->entered);
	completion_reinit(&f->release);
	fault_check(queue_work(queue,&f->blocker));
	fault_check(!selftest_wait_completion(&f->entered));
	smmu_write(&f->hw,SMMU_GR0_SCR0,SMMU_SCR0_GFIE);
	smmu_write(&f->hw,SMMU_GR0_GFSR,1);
	fault_check(smmu_fault_irq(0,&f->hw));
	fault_check(!(smmu_read(&f->hw,SMMU_GR0_SCR0)&SMMU_SCR0_GFIE));
	smmu_fault_stop(&f->hw);
	fault_check(!work_pending(&f->hw.fault_work));
	f->hw.base=NULL;
	fault_check(!smmu_fault_irq(0,&f->hw));
	complete(&f->release);
	flush_workqueue(queue);
	destroy_workqueue(queue);
	free(f);
	log_info("ARM SMMU fault worker self test: %u passed, %u failed",passed,failed);
	#undef fault_check
	return failed?EIO:0;
}

/*
 * The storm tests' console: counts the lines it takes, refuses storm_runs
 * lines from write number storm_refuse_at, and while a storm's total is
 * written raises a fault on storm_raise's context 0.
 */
static unsigned storm_written,storm_refused,storm_refuse_at,storm_runs,storm_raised;
static smmu_fault_fixture*storm_raise;
static workqueue*storm_queue;
static bool storm_pending;

static bool smmu_storm_write(const char*line,size_t length){
	unsigned index=storm_written+storm_refused+1U;
	(void)length;
	if(storm_raise&&strstr(line,"fault storm over,")){
		smmu_fault_fixture*f=storm_raise;
		uint32_t cb=smmu_context_base(&f->hw,0);
		storm_raise=NULL;
		storm_raised++;
		smmu_write(&f->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE);
		smmu_write(&f->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
		mmio_write64(f->hw.base+cb+SMMU_CB_FAR,UINT64_C(0x50000000));
		/*
		 * The fault arrives while the total is written. With fault_lock
		 * free here, handle it now, as the IRQ would; with it held, the
		 * IRQ would wait for the line, so it stays pending until then.
		 */
		storm_pending=spinlock_trylock(&f->hw.fault_lock)!=0;
		if(!storm_pending){
			spinlock_unlock(&f->hw.fault_lock);
			uintn_t flags=irq_save();
			(void)smmu_fault_irq(0,&f->hw);
			irq_restore(flags);
			flush_workqueue(storm_queue);
		}
	}
	if(storm_refuse_at&&index>=storm_refuse_at&&index<storm_refuse_at+(storm_runs?storm_runs:1U)){
		storm_refused++;
		return false;
	}
	storm_written++;
	return true;
}

static smmu_fault_fixture*smmu_storm_fixture(workqueue*queue,unsigned period_ms){
	static const arm_smmu_profile profile={.version=ARM_SMMU_V2};
	smmu_fault_fixture*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	/* f is zeroed; a compound literal of the whole hw would sit on the stack */
	f->hw.dev=&f->dev;
	f->hw.profile=&profile;
	f->hw.base=(void*)f->registers;
	f->hw.size=sizeof(f->registers);
	f->hw.num_context_banks=1;
	f->hw.pgshift=12;
	f->hw.numpage=2;
	strlcpy(f->dev.id,"smmu-storm-test",sizeof(f->dev.id));
	f->hw.context_active[0]=true;
	smmu_fault_init(&f->hw);
	f->hw.fault_queue=queue;
	f->hw.fault_period_ms=period_ms;
	f->hw.fault_write=smmu_storm_write;
	storm_written=storm_refused=storm_refuse_at=storm_runs=storm_raised=0;
	storm_raise=NULL;
	storm_queue=queue;
	storm_pending=false;
	return f;
}

/* count faults on context 0, each handled by the IRQ path and its worker; how many were terminated */
static unsigned smmu_storm_flood(smmu_fault_fixture*f,workqueue*queue,unsigned count){
	uint32_t cb=smmu_context_base(&f->hw,0);
	unsigned terminated=0;
	for(unsigned i=0;i<count;i++){
		smmu_write(&f->hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_CFIE|SMMU_SCTLR_CFRE);
		smmu_write(&f->hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
		smmu_write(&f->hw,cb+SMMU_CB_RESUME,0);
		mmio_write64(f->hw.base+cb+SMMU_CB_FAR,UINT64_C(0x40000000)+i*0x1000U);
		uintn_t flags=irq_save();
		(void)smmu_fault_irq(0,&f->hw);
		irq_restore(flags);
		terminated+=smmu_read(&f->hw,cb+SMMU_CB_RESUME)==SMMU_RESUME_TERMINATE;
		flush_workqueue(queue);
	}
	return terminated;
}

/*
 * A storm on one context: the first SMMU_FAULT_LINES faults in full, the
 * rest counted into one summary per flush, and a total once a flush finds
 * the context quiet. Every fault is still terminated, and a line the
 * console refuses keeps its count for a later line.
 */
static int smmu_fault_storm_selftest(void){
	const unsigned faults=SMMU_FAULT_LINES+24U;
	unsigned passed=0,failed=0;
	smmu_fault_fixture*f;
	arm_smmu_fault_storm*storm;
	#define storm_check(c) do{if(c)passed++;else{failed++;log_error("FAIL: fault storm: %s",#c);}}while(0)
	workqueue*queue=alloc_ordered_workqueue("smmu-storm-test",WQ_HIGHPRI);
	if(!queue)return ENOMEM;
	if(!(f=smmu_storm_fixture(queue,0))){
		destroy_workqueue(queue);
		return ENOMEM;
	}
	/* the third full line is refused: its fault goes into the summary */
	storm_refuse_at=3;
	storm_check(smmu_storm_flood(f,queue,faults)==faults);
	storm=f->hw.fault_storms?&f->hw.fault_storms->context[0]:NULL;
	storm_check(storm_written==SMMU_FAULT_LINES&&storm_refused==1U);
	storm_check(storm&&storm->quiet==24U&&storm->total==faults);
	storm_check(storm&&storm->last_far==UINT64_C(0x40000000)+(faults-1U)*0x1000U);
	/* a refused summary keeps its count */
	storm_refuse_at=storm_written+storm_refused+1U;
	smmu_fault_flush(&f->hw);
	storm_check(storm_written==SMMU_FAULT_LINES&&storm_refused==2U&&storm&&storm->quiet==24U);
	smmu_fault_flush(&f->hw);
	storm_check(storm_written==SMMU_FAULT_LINES+1U&&storm&&!storm->quiet);
	/* so does a refused total */
	storm_refuse_at=storm_written+storm_refused+1U;
	smmu_fault_flush(&f->hw);
	storm_check(storm_refused==3U&&storm&&storm->total==faults);
	/* a fault raised while the total is written belongs to the next storm */
	storm_raise=f;
	smmu_fault_flush(&f->hw);
	storm_check(storm_raised==1U);
	storm_check(storm_written==SMMU_FAULT_LINES+2U&&storm&&!storm->total&&!storm->reported);
	if(storm_pending){
		uintn_t irq_flags=irq_save();
		storm_check(smmu_fault_irq(0,&f->hw));
		irq_restore(irq_flags);
		flush_workqueue(queue);
	}
	storm_check(storm_written==SMMU_FAULT_LINES+3U&&storm&&storm->total==1U&&storm->reported==1U&&!storm->quiet);
	smmu_fault_flush(&f->hw);
	smmu_fault_flush(&f->hw);
	storm_check(storm_written==SMMU_FAULT_LINES+3U&&storm&&!storm->total&&!storm->reported);
	/* a short storm is shown in full and ends without a summary or total */
	storm_check(smmu_storm_flood(f,queue,5U)==5U);
	smmu_fault_flush(&f->hw);
	smmu_fault_flush(&f->hw);
	storm_check(storm_written==SMMU_FAULT_LINES+8U&&storm&&!storm->total&&!storm->reported);
	smmu_fault_stop(&f->hw);
	free(f);
	/* a period: the delayed flush runs, queues itself again, and is cancelled by a stop */
	if(!(f=smmu_storm_fixture(queue,60000U))){
		destroy_workqueue(queue);
		return ENOMEM;
	}
	storm_check(smmu_storm_flood(f,queue,faults)==faults);
	arm_smmu_fault_storms*storms=f->hw.fault_storms;
	storm_check(storms&&delayed_work_pending(&storms->flush));
	storm_check(storms&&flush_delayed_work(&storms->flush));
	storm_check(storm_written==SMMU_FAULT_LINES+1U&&storms&&delayed_work_pending(&storms->flush));
	storm_check(storms&&flush_delayed_work(&storms->flush));
	storm_check(storm_written==SMMU_FAULT_LINES+2U&&storms&&!delayed_work_pending(&storms->flush));
	storm_check(smmu_storm_flood(f,queue,faults)==faults);
	storm_check(storm_written==2U*SMMU_FAULT_LINES+2U&&storms&&delayed_work_pending(&storms->flush));
	/* the total at stop is retried while the console refuses it */
	storm_refuse_at=storm_written+storm_refused+1U;
	storm_runs=SMMU_FAULT_STOP_TRIES-1U;
	smmu_fault_stop(&f->hw);
	storm_check(storm_written==2U*SMMU_FAULT_LINES+3U&&!f->hw.fault_storms);
	storm_check(storm_refused==SMMU_FAULT_STOP_TRIES-1U);
	free(f);
	destroy_workqueue(queue);
	log_info("ARM SMMU fault storm self test: %u passed, %u failed",passed,failed);
	#undef storm_check
	return failed?EIO:0;
}

/*
 * Global faults with GFIE off: the reset clears GFIE and GCFGFIE whatever
 * firmware left, each event that reads GFSR reports a fault once and clears
 * it, and nothing reads GFSR while no event happens.
 */
typedef struct smmu_gfsr_fixture{
	arm_smmu_hw hw;
	device dev,consumer;
	work_struct blocker;
	completion entered,release;
	uint64_t tree[64];
	fdt fdt;
	uint32_t registers[0x3000U/sizeof(uint32_t)];
	uint32_t scr0;
	unsigned gfsr_reads,gfsr_clears;
	bool sync_stuck;
}smmu_gfsr_fixture;

static unsigned gfsr_lines;
static char gfsr_line[160];

static bool smmu_gfsr_line(const char*line,size_t length){
	(void)length;
	gfsr_lines++;
	strlcpy(gfsr_line,line,sizeof(gfsr_line));
	return true;
}

static uint32_t smmu_gfsr_read(void*data,uint32_t offset){
	smmu_gfsr_fixture*f=data;
	uint32_t value;
	if(offset>=sizeof(f->registers)){
		return 0;
	}
	value=f->registers[offset/sizeof(uint32_t)];
	if(offset==SMMU_GR0_GFSR){
		f->gfsr_reads++;
	}
	if(offset==SMMU_GR0_TLBGSTATUS&&f->sync_stuck){
		value|=SMMU_TLB_ACTIVE;
	}
	if(offset==smmu_context_base(&f->hw,0)+SMMU_CB_TLBSTATUS&&f->sync_stuck){
		value|=SMMU_TLB_ACTIVE;
	}
	return value;
}

/* Global and context fault status are write-one-to-clear. */
static void smmu_gfsr_store(smmu_gfsr_fixture*f,uint32_t offset,uint32_t value){
	if(offset>=sizeof(f->registers)){
		return;
	}
	if(offset==SMMU_GR0_GFSR||
	   (f->hw.num_context_banks&&offset==smmu_context_base(&f->hw,0)+SMMU_CB_FSR)){
		if(offset==SMMU_GR0_GFSR)f->gfsr_clears++;
		f->registers[offset/sizeof(uint32_t)]&=~value;
		return;
	}
	if(offset==SMMU_GR0_SCR0){
		f->scr0=value;
	}
	f->registers[offset/sizeof(uint32_t)]=value;
}

static void smmu_gfsr_write(void*data,uint32_t offset,uint64_t value,size_t size){
	smmu_gfsr_fixture*f=data;
	smmu_gfsr_store(f,offset,(uint32_t)value);
	if(size==sizeof(uint64_t)){
		smmu_gfsr_store(f,offset+4U,(uint32_t)(value>>32));
	}
}

static const struct smmu_test_mmio smmu_gfsr_mmio={.read=smmu_gfsr_read,.write=smmu_gfsr_write};

static void smmu_gfsr_blocker(work_struct*work){
	smmu_gfsr_fixture*f=container_of_work(work,smmu_gfsr_fixture,blocker);
	complete(&f->entered);
	(void)selftest_wait_completion(&f->release);
}

/* A global fault the next event finds. */
static void smmu_gfsr_arm(smmu_gfsr_fixture*f,uint32_t gfsr){
	f->registers[SMMU_GR0_GFSR/sizeof(uint32_t)]=gfsr;
	f->registers[SMMU_GR0_GFSYNR0/sizeof(uint32_t)]=0x11U;
	f->gfsr_clears=0;
	gfsr_lines=0;
	gfsr_line[0]=0;
}

/* Whether the fault was reported in exactly one line and cleared. */
static bool smmu_gfsr_shown(smmu_gfsr_fixture*f,uint32_t gfsr){
	char expected[48];
	snprintf(expected,sizeof(expected),"global fault %#x syndrome 0x11/",gfsr);
	if(f->registers[SMMU_GR0_GFSR/sizeof(uint32_t)]){
		return false;
	}
	return gfsr_lines==1U&&strstr(gfsr_line,expected)!=NULL;
}

static bool smmu_gfsr_reported(smmu_gfsr_fixture*f,workqueue*queue,uint32_t gfsr){
	flush_workqueue(queue);
	return smmu_gfsr_shown(f,gfsr);
}

static __attribute__((noinline)) int smmu_global_fault_selftest(void){
	static const arm_smmu_profile profile={.version=ARM_SMMU_V2};
	driver private_driver={.features={.private_iommu=true}};
	iommu_fwspec spec={.args_count=1U,.args={0x10U}};
	smmu_gfsr_fixture*f=zalloc(sizeof(*f));
	iommu_domain*core=NULL;
	workqueue*queue;
	unsigned passed=0;
	unsigned failed=0;
	size_t unmapped;
	bool attached=false;
	bool shown;
	int error;
	#define gfsr_check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: global fault: %s",w);}}while(0)
	if(!f){
		return ENOMEM;
	}
	queue=alloc_ordered_workqueue("smmu-gfsr-test",WQ_HIGHPRI);
	if(!queue){
		free(f);
		return ENOMEM;
	}
	strlcpy(f->dev.id,"smmu-gfsr-test",sizeof(f->dev.id));
	f->dev.data=&f->hw;
	f->consumer.driver=&private_driver;
	f->hw.dev=&f->dev;
	f->hw.profile=&profile;
	f->hw.base=(uint8_t*)f->registers;
	f->hw.size=sizeof(f->registers);
	f->hw.test_mmio=&smmu_gfsr_mmio;
	f->hw.test_data=f;
	f->hw.provider=(iommu_provider){.dev=&f->dev,.ops=&smmu_ops,.private=&f->hw};
	mutex_init(&f->hw.lock,"smmu-gfsr-test");
	smmu_fault_init(&f->hw);
	f->hw.fault_queue=queue;
	f->hw.fault_write=smmu_gfsr_line;
	INIT_WORK(&f->blocker,smmu_gfsr_blocker);
	f->fdt=f->tree;
	if(fdt_create_empty_tree(f->fdt,sizeof(f->tree))||fdt_add_subnode(f->fdt,0,"smmu")<0){
		gfsr_check(false,"build the provider node");
		goto out;
	}
	f->dev.of=(of_node){.fdt=&f->fdt,.node=fdt_path_offset(f->fdt,"/smmu")};
	f->registers[SMMU_GR0_ID0/sizeof(uint32_t)]=SMMU_ID0_S1TS|SMMU_ID0_SMS|SMMU_ID0_NUMSIDB|2U;
	f->registers[SMMU_GR0_ID1/sizeof(uint32_t)]=1U;
	f->registers[SMMU_GR0_ID2/sizeof(uint32_t)]=SMMU_ID2_PTFS_4K;
	/* firmware left both global fault interrupts on and the client port open */
	f->registers[SMMU_GR0_SCR0/sizeof(uint32_t)]=SMMU_SCR0_GFIE|SMMU_SCR0_GCFGFIE;
	/* a reset whose sync times out closes the client port and turns the interrupts off */
	f->sync_stuck=true;
	error=smmu_test_probe_config(&f->hw);
	f->sync_stuck=false;
	/* Keep unmatched streams faulting and fault reporting enabled,
	 * but neither global interrupt may fire after the failed reset. */
	const uint32_t closed=SMMU_SCR0_USFCFG|SMMU_SCR0_GFRE|
		SMMU_SCR0_GCFGFRE|SMMU_SCR0_PTM|SMMU_SCR0_VMIDPNE;
	gfsr_check(error==ETIMEDOUT&&f->scr0==closed&&
		f->registers[SMMU_GR0_SCR0/sizeof(uint32_t)]==closed,
		"a reset sync timeout keeps unmatched streams faulting and the fault policy");
	free(f->hw.streams);
	f->hw.streams=NULL;
	f->scr0=0;
	f->registers[SMMU_GR0_SCR0/sizeof(uint32_t)]=SMMU_SCR0_GFIE|SMMU_SCR0_GCFGFIE|SMMU_SCR0_CLIENTPD;
	error=smmu_test_probe_config(&f->hw);
	gfsr_check(!error&&(f->scr0&SMMU_SCR0_GFRE)&&(f->scr0&SMMU_SCR0_GCFGFRE)&&
		!(f->scr0&(SMMU_SCR0_GFIE|SMMU_SCR0_GCFGFIE)),
		"reset writes sCR0 with GFRE and without the GFIE and GCFGFIE firmware left");
	if(error){
		goto out;
	}
	core=smmu_ops.domain_alloc(&f->hw.provider,&f->consumer,&spec,1U);
	if(!core){
		gfsr_check(false,"allocate a domain");
		goto out;
	}
	smmu_gfsr_arm(f,0x2U);
	error=smmu_ops.attach_dev(core,&f->consumer,&spec,1U);
	attached=!error;
	gfsr_check(!error&&smmu_gfsr_reported(f,queue,0x2U),"attach reports and clears a global fault");
	if(error){
		goto out;
	}
	f->gfsr_reads=0;
	error=smmu_ops.map(core,0x4000U,0x100000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE);
	unmapped=smmu_ops.unmap(core,0x4000U,PAGE_SIZE);
	flush_workqueue(queue);
	gfsr_check(!error&&unmapped==PAGE_SIZE&&!f->gfsr_reads,"GFSR is not read while no event happens");
	smmu_gfsr_arm(f,0x4U);
	error=smmu_ops.map(core,0x4001U,0x100000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE);
	gfsr_check(error&&smmu_gfsr_reported(f,queue,0x4U),"a failed map reports and clears a global fault");
	smmu_gfsr_arm(f,0x8U);
	unmapped=smmu_ops.unmap(core,0x8001U,PAGE_SIZE);
	gfsr_check(!unmapped&&smmu_gfsr_reported(f,queue,0x8U),"a failed unmap reports and clears a global fault");
	/* a flush that times out leaves the unmap pending, and map refuses */
	error=smmu_ops.map(core,0xc000U,0x100000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE);
	f->sync_stuck=true;
	unmapped=smmu_ops.unmap(core,0xc000U,PAGE_SIZE);
	f->sync_stuck=false;
	flush_workqueue(queue);
	shown=!error&&!unmapped&&((arm_smmu_domain*)core->private)->unmap_done;
	smmu_gfsr_arm(f,0x100U);
	error=smmu_ops.map(core,0x10000U,0x200000U,PAGE_SIZE,IOMMU_READ|IOMMU_WRITE);
	gfsr_check(shown&&error==EBUSY&&smmu_gfsr_reported(f,queue,0x100U),
		"a map refused for a pending unmap reports and clears a global fault");
	unmapped=smmu_ops.unmap(core,0xc000U,PAGE_SIZE);
	gfsr_check(unmapped==PAGE_SIZE&&!((arm_smmu_domain*)core->private)->unmap_done,
		"the pending unmap completes once its flush succeeds");
	smmu_gfsr_arm(f,0x10U);
	f->sync_stuck=true;
	error=smmu_global_flush(&f->hw);
	f->sync_stuck=false;
	gfsr_check(error==ETIMEDOUT&&smmu_gfsr_reported(f,queue,0x10U),
		"a TLB sync timeout reports and clears a global fault");
	smmu_gfsr_arm(f,0x20U);
	error=smmu_ops.attach_dev(core,&f->consumer,&spec,1U);
	gfsr_check(error==EEXIST&&smmu_gfsr_reported(f,queue,0x20U),"a failed attach reports and clears a global fault");
	smmu_gfsr_arm(f,0x40U);
	error=smmu_ops.detach_dev(core,&f->consumer);
	if(!error){
		attached=false;
	}
	gfsr_check(!error&&smmu_gfsr_reported(f,queue,0x40U),"detach reports and clears a global fault");
	completion_init(&f->entered,"smmu-gfsr-enter");
	completion_init(&f->release,"smmu-gfsr-release");
	/* Hold the worker so stop must report both raw and cached events. */
	static const struct{
		bool cached,timeout;
		const char*name;
	}cases[]={
		{false,false,"a latched fault does not fail stop"},
		{true,false,"a cached fault does not fail stop"},
		{true,true,"a cached fault does not mask a stop sync timeout"},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		f->hw.configured=true;
		f->registers[SMMU_GR0_SCR0/sizeof(uint32_t)]=closed&~SMMU_SCR0_USFCFG;
		completion_reinit(&f->entered);
		completion_reinit(&f->release);
		gfsr_check(queue_work(queue,&f->blocker),"hold the fault worker");
		gfsr_check(!selftest_wait_completion(&f->entered),"the fault worker is held");
		smmu_gfsr_arm(f,0x80U);
		if(cases[i].cached){
			(void)smmu_fault_check_global(&f->hw,"prior event",false);
			gfsr_check(!f->registers[SMMU_GR0_GFSR/sizeof(uint32_t)]&&
				f->hw.global_fault==0x80U&&!gfsr_lines,"only the cached fault remains");
		}
		f->sync_stuck=cases[i].timeout;
		error=smmu_test_handoff_stop(&f->hw);
		f->sync_stuck=false;
		shown=smmu_gfsr_shown(f,0x80U);
		complete(&f->release);
		flush_workqueue(queue);
		gfsr_check(error==(cases[i].timeout?ETIMEDOUT:0)&&shown&&gfsr_lines==1U&&
			f->gfsr_clears==1U&&f->scr0==closed&&!f->hw.configured,cases[i].name);
	}
out:
	if(attached){
		(void)smmu_ops.detach_dev(core,&f->consumer);
	}
	if(core){
		smmu_ops.domain_free(core);
	}
	smmu_fault_stop(&f->hw);
	flush_workqueue(queue);
	destroy_workqueue(queue);
	free(f->hw.streams);
	free(f);
	log_info("ARM SMMU global fault self test: %u passed, %u failed",passed,failed);
	#undef gfsr_check
	return failed?EIO:0;
}

static __attribute__((noinline)) int arm_smmu_qcom_count_selftest(void){
	device *dev = zalloc(sizeof(*dev));
	arm_smmu_hw *hw = zalloc(sizeof(*hw));
	int r = ENOMEM;

	if (!dev||!hw)
		goto out;
	hw->dev = dev;
	hw->profile = &arm_smmu_profile_msm8998_v2;
	memcpy(dev->id, "smmu-count-test", sizeof("smmu-count-test"));
	hw->num_context_banks=13U;
	hw->num_s2_context_banks=3U;
	if (smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 12U ||
	    hw->num_s2_context_banks != 3U) {
		r = EIO;
		goto out;
	}
	hw->profile = &arm_smmu_profile_sdm630_v2;
	hw->num_context_banks=21U;
	if (smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 7U) {
		r = EIO;
		goto out;
	}
	hw->num_context_banks=14U;
	if (smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 13U) {
		r = EIO;
		goto out;
	}
	hw->num_context_banks=5U;
	if (smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 2U) {
		r = EIO;
		goto out;
	}
	hw->num_context_banks=20U;
	if (smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 20U) {
		r = EIO;
		goto out;
	}
	hw->profile = &arm_smmu_profile_qcom_v2;
	hw->num_context_banks=13U;
	r = smmu_qcom_limit_context_banks(hw) || hw->num_context_banks != 13U ? EIO : 0;
out:
	free(hw);
	free(dev);
	return r;
}

typedef struct arm_smmu_bypass_fixture{
	device dev;
	arm_smmu_hw hw;
	uint8_t registers[0x10000];
}arm_smmu_bypass_fixture;

static void arm_smmu_bypass_fixture_init(
	arm_smmu_bypass_fixture*test,unsigned contexts,unsigned stage2,unsigned groups
){
	memzero(&test->dev,sizeof(test->dev));
	memzero(&test->hw,sizeof(test->hw));
	memzero(test->registers,sizeof(test->registers));
	strlcpy(test->dev.id,"smmu-bypass-test",sizeof(test->dev.id));
	test->hw=(arm_smmu_hw){
		.dev=&test->dev,.profile=&arm_smmu_profile_qcom_v2,
		.base=test->registers,.size=sizeof(test->registers),
		.pgshift=12U,.numpage=2U,.num_context_banks=contexts,
		.num_s2_context_banks=stage2,.num_mapping_groups=groups,
		.stream_match=true,
	};
}

static __attribute__((noinline)) int arm_smmu_qcom_bypass_selftest(void){
	arm_smmu_bypass_fixture*test=zalloc(sizeof(*test));
	uint32_t saved;
	int r=0;
	if(!test)return ENOMEM;
	arm_smmu_bypass_fixture_init(test,8U,2U,4U);
	smmu_write(&test->hw,SMMU_GR0_SMR(3),SMMU_SMR_VALID);
	smmu_write(&test->hw,SMMU_GR0_SMR(2),SMMU_SMR_VALID);
	saved=0x12345678U;
	smmu_write(&test->hw,SMMU_GR0_S2CR(1),saved);
	if(smmu_qcom_configure_bypass(&test->hw)||test->hw.qcom_bypass_quirk||
		smmu_read(&test->hw,SMMU_GR0_S2CR(1))!=saved){
		r=EIO;
		goto out;
	}
	arm_smmu_bypass_fixture_init(test,8U,2U,140U);
	for(unsigned i=0;i<128U;i++){
		smmu_write(&test->hw,SMMU_GR0_SMR(i),SMMU_SMR_VALID);
		smmu_write(&test->hw,SMMU_GR0_S2CR(i),0x1000U+i);
	}
	if(smmu_qcom_configure_bypass(&test->hw)!=EBUSY||
		test->hw.num_mapping_groups!=140U||
		smmu_read(&test->hw,SMMU_GR0_S2CR(127))!=0x107fU){
		r=EIO;
		goto out;
	}
	arm_smmu_bypass_fixture_init(test,8U,2U,140U);
	saved=0xdeadbeefU;
	smmu_write(&test->hw,SMMU_GR0_S2CR(127),saved);
	if(smmu_qcom_bypass_probe_result(
		&test->hw,127U,saved,SMMU_S2CR_TYPE_FAULT)||
		!test->hw.qcom_bypass_quirk||test->hw.bypass_context_bank!=7U||
		test->hw.num_mapping_groups!=128U||!test->hw.context_owned[7U]||
		smmu_read(&test->hw,SMMU_GR1_CBAR(7U)+smmu_gr1_base(&test->hw))!=
		SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS||
		smmu_read(&test->hw,SMMU_GR0_S2CR(127))!=7U){
		r=EIO;
		goto out;
	}
	arm_smmu_bypass_fixture_init(test,3U,2U,4U);
	saved=0x87654321U;
	smmu_write(&test->hw,SMMU_GR0_S2CR(0),saved);
	if(smmu_qcom_bypass_probe_result(
		&test->hw,0U,saved,SMMU_S2CR_TYPE_FAULT)!=ENOSPC||
		test->hw.qcom_bypass_quirk||
		smmu_read(&test->hw,SMMU_GR0_S2CR(0))!=saved)r=EIO;
	out:
	free(test);
	return r;
}

static __attribute__((noinline)) int arm_smmu_qcom_adreno_bypass_selftest(void){
	arm_smmu_bypass_fixture*test=zalloc(sizeof(*test));
	uint64_t*storage=zalloc(512U);
	arm_smmu_stream streams[4]={0};
	fdt tree=storage;
	uint32_t s2cr;
	int r=EIO,node;
	if(!test||!storage){free(test);free(storage);return ENOMEM;}
	if(fdt_create_empty_tree(tree,512U)||(node=fdt_add_subnode(tree,0,"smmu"))<0||
		fdt_setprop_string(tree,node,"compatible","qcom,adreno-smmu"))goto out;
	arm_smmu_bypass_fixture_init(test,8U,0U,4U);
	test->dev.of=(of_node){.fdt=&tree,.node=node};
	for(unsigned i=0;i<4U;i++)smmu_write(&test->hw,SMMU_GR0_SMR(i),SMMU_SMR_VALID);
	if(smmu_qcom_configure_bypass(&test->hw)!=EBUSY||test->hw.qcom_bypass_quirk)goto out;
	arm_smmu_bypass_fixture_init(test,8U,0U,4U);
	test->dev.of=(of_node){.fdt=&tree,.node=node};
	test->hw.streams=streams;
	if(smmu_qcom_bypass_probe_result(&test->hw,3U,0U,SMMU_S2CR_TYPE_FAULT)||
		!test->hw.qcom_bypass_quirk||test->hw.bypass_context_bank!=7U||
		!test->hw.context_owned[7U]||test->hw.context_owned[0U])goto out;
	smmu_write_default_s2cr(&test->hw,2U,false);
	s2cr=smmu_read(&test->hw,SMMU_GR0_S2CR(2U));
	if((s2cr&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS||(s2cr&SMMU_S2CR_CBNDX_MASK)!=7U)goto out;
	streams[1]=(arm_smmu_stream){.id=0U,.refs=1U,.valid=true};
	smmu_write(&test->hw,SMMU_GR0_S2CR(1U),0U);
	smmu_unmap_stream(&test->hw,1U);
	s2cr=smmu_read(&test->hw,SMMU_GR0_S2CR(1U));
	if((s2cr&SMMU_S2CR_TYPE_MASK)==SMMU_S2CR_TYPE_BYPASS||(s2cr&SMMU_S2CR_CBNDX_MASK)!=7U)goto out;
	r=0;
out:
	free(storage);
	free(test);
	return r;
}

static int arm_smmu_selftest(void){
	unsigned passed=0,failed=0;
	const arm_smmu_profile qcom = {.qcom = true};
	const arm_smmu_profile legacy = {.s2cr_shcfg = true};
	arm_smmu_hw*hw=zalloc(sizeof(*hw));
	uint8_t *registers = zalloc(3 * PAGE_SIZE);
	if(!hw)return ENOMEM;
	*hw=(arm_smmu_hw){.profile=&qcom};
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(
		smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,0,true),
		"accept a direct context with advisory fields implemented as RAZ/WI"
	);
	check(
		smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,SMMU_SCTLR_M,false),
		"accept a translated stage-1 context"
	);
	check(!smmu_context_mode_valid(0,0,true),"reject a context with the wrong CBAR translation type");
	check(
		!smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,SMMU_SCTLR_M,true),
		"reject an enabled translation context for direct DMA"
	);
	check(
		!smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,0,false),
		"reject a disabled translation context for translated DMA"
	);
	check(smmu_limit_iova_bits(48U,false)==48U,"retain a 48-bit IOVA width without the three-level quirk");
	check(smmu_limit_iova_bits(48U,true)==39U,"limit a downstream three-level SMMU to a 39-bit IOVA width");
	check(smmu_limit_iova_bits(36U,true)==36U,"retain a narrower hardware IOVA width in three-level mode");
	check(!private_domains(),"private SMMU domains isolate identical IOVAs and retire every context");
	check(!mmu500_prefetch(),"MMU-500 contexts disable prefetch without changing other banks or implementations");
	check(!walk_attributes(),"SMMUv1/v2 table walks follow local and inherited provider DMA coherence");
	check(!adreno_context_banks(),"reserve GPU context bank zero and leave later banks to other consumers");
	check(!gpu_context_reclaim(),"the GPU takes back bank 0 left on only when its own streams alone use it");
	check(!gpu_reclaim_attach(),"a reclaimed bank handed off at attach is released by detach, rollback and free");
	check(!display_domains(),"secure and unsecure display contexts retain isolated translations");
	check(!qcom_context_policy(),"Qualcomm client and stream policies select isolated contexts and reject conflicts");
	check(!arm_smmu_qcom_count_selftest(),
		"Qualcomm profiles cap only sourced context-bank counts");
	check(!arm_smmu_qcom_bypass_selftest(),
		"Qualcomm bypass probing preserves streams and reserves only a reliable bank");
	check(!arm_smmu_qcom_adreno_bypass_selftest(),
		"Adreno SMMU probes the bypass quirk and never writes a bypass stream");
	check(!attach_before_tbu(),
		"retry retained unmap from the remaining range before optional TBU probe");
	check(smmu_fault_status(0x400U)==0,"ignore implementation-defined non-fault FSR bits");
	check(
		smmu_fault_status(0x40000402U)==(SMMU_FSR_SS|SMMU_FSR_TF),
		"retain defined translation and stalled fault status bits"
	);
	check(registers != NULL, "allocate isolated SMMU register storage");
	fdt binding=zalloc(512);
	if(!binding){free(registers);free(hw);return ENOMEM;}
	if(fdt_create_empty_tree(binding,512)){
		free(binding);
		free(registers);
		free(hw);
		return EIO;
	}
	device consumer={.of={.fdt=&binding,.node=0}};
	check(!smmu_consumer_dma_direct(&consumer),"ordinary consumers use translated domains");
	check(!fdt_setprop(binding,0,"qcom,iommu-s1-bypass",NULL,0)&&smmu_consumer_dma_direct(&consumer),
		"honor the legacy GENI stage-1 bypass binding");
	fdt_delprop(binding,0,"qcom,iommu-s1-bypass");
	check(!fdt_setprop(binding,0,"qcom,smmu-s1-bypass",NULL,0)&&smmu_consumer_dma_direct(&consumer),
		"preserve the existing stage-1 bypass binding");
	free(binding);
	if (registers) {
		hw->base = registers;
		smmu_write_bypass(hw, 0);
		check(smmu_read(hw, SMMU_GR0_S2CR(0)) == 0x10000U,
		      "Qualcomm bypass excludes the legacy shareability field");
		hw->qcom_bypass_quirk = true;
		hw->bypass_context_bank = 82;
		smmu_write_bypass(hw, 0);
		check(smmu_read(hw, SMMU_GR0_S2CR(0)) == 82U,
		      "Qualcomm emulated bypass selects only its reserved context");
		hw->profile = &legacy;
		hw->qcom_bypass_quirk = false;
		smmu_write_bypass(hw, 0);
		check(smmu_read(hw, SMMU_GR0_S2CR(0)) == 0x10300U,
		      "legacy stream mappings retain non-shareable configuration");
		const arm_smmu_profile profile = {.version = ARM_SMMU_V2};
		arm_lpae_page root = {.dma = 0x12345000U};
		arm_smmu_domain domain = {.hw = hw, .asid = 1,
			.table = {.root = &root, .iova_bits = 36}};
		hw->profile = &profile;
		hw->size = 3 * PAGE_SIZE;
		hw->pgshift = 12;
		hw->numpage = 2;
		hw->num_context_banks = 1;
		uint32_t cb = smmu_context_base(hw, 0);
		smmu_write(hw, cb + SMMU_CB_SCTLR, SMMU_SCTLR_CFCFG);
		check(!smmu_program_context(&domain) &&
		      (smmu_read(hw, cb + SMMU_CB_SCTLR) &
		       (SMMU_SCTLR_HUPCF | SMMU_SCTLR_CFCFG | SMMU_SCTLR_CFIE | SMMU_SCTLR_CFRE | SMMU_SCTLR_M)) ==
		      (SMMU_SCTLR_HUPCF | SMMU_SCTLR_CFIE | SMMU_SCTLR_CFRE | SMMU_SCTLR_M),
		      "ordinary DMA terminates faults while retaining translation and fault IRQs");
		check(smmu_context_mode_valid(SMMU_CBAR_TYPE_S1_TRANS_S2_BYPASS,
			SMMU_SCTLR_M|SMMU_SCTLR_CFCFG,false),"accept firmware stall mode independently of translation mode");
		domain.handoff_context=true;
		smmu_write(hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_M|SMMU_SCTLR_CFCFG);
		check(!smmu_program_context(&domain)&&(smmu_read(hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFCFG),
			"retain the fault policy of a reused firmware context");
		smmu_write(hw,cb+SMMU_CB_SCTLR,SMMU_SCTLR_M|SMMU_SCTLR_CFCFG);
		smmu_write(hw,cb+SMMU_CB_FSR,SMMU_FSR_SS|SMMU_FSR_TF);
		smmu_write(hw,cb+SMMU_CB_RESUME,0);
		check(!smmu_program_context(&domain)&&
			smmu_read(hw,cb+SMMU_CB_RESUME)==SMMU_RESUME_TERMINATE&&
			(smmu_read(hw,cb+SMMU_CB_SCTLR)&SMMU_SCTLR_CFCFG),
			"terminate a request that stalled before the takeover");
		domain.handoff_context=false;
		domain.core.dma_direct=true;
		check(!smmu_program_context(&domain)&&
			!(smmu_read(hw,cb+SMMU_CB_SCTLR)&(SMMU_SCTLR_M|SMMU_SCTLR_CFCFG)),
			"stage-1 bypass contexts also terminate faults");
		smmu_write(hw,cb+SMMU_CB_RESUME,0);
		check(smmu_complete_fault(hw,0,SMMU_FSR_SS|SMMU_FSR_TF,ENOSYS)==ENOSYS&&
			smmu_read(hw,cb+SMMU_CB_RESUME)==SMMU_RESUME_TERMINATE,
			"terminate a stalled request after acknowledging its fault");
		check(smmu_complete_fault(hw,0,SMMU_FSR_SS|SMMU_FSR_TF,EAGAIN)==EAGAIN&&
			!smmu_read(hw,cb+SMMU_CB_RESUME),"retry only an explicitly repaired fault");
		check(smmu_complete_fault(hw,1,SMMU_FSR_TF,ENOSYS)==EINVAL,"reject an unowned context index");
		smmu_write(hw,cb+SMMU_CB_RESUME,0);
		(void)smmu_complete_fault(hw,0,SMMU_FSR_TF,ENOSYS);
		check(!smmu_read(hw,cb+SMMU_CB_RESUME),"do not resume a request that never stalled");
		free(registers);
	}
	free(hw);
	check(arm_smmu_pgtable_selftest()==0,"stage-1 DMA permissions and nonidentity RAM translations");
	check(arm_smmu_arm32_pgtable_selftest()==0,"ARM32 LPAE keeps 4 KiB leaves and a 32-bit IOVA aperture");
	check(arm_smmu_block_selftest()==0,"large leaves, rollback and page-table reuse");
	check(arm_smmu_lifecycle_selftest()==0,"page-table cache invalidation and destroy lifecycle");
	check(arm_smmu_iova_selftest()==0,"free IOVA search skips scattered and long mapped runs");
	check(smmu_fault_selftest()==0,"bounded fault storm reporting and queued teardown");
	check(smmu_fault_storm_selftest()==0,"a fault storm prints a bounded number of lines per context");
	check(previous_drop()==0,"a previous system's streams that nobody attached are cut off, with the banks they used, and no other");
	check(smmu_global_fault_selftest()==0,"global faults are read and cleared at events with GFIE off");
	check(previous_fence()==0,"a previous system's bank faults once a table of any level was freed, and only then");
	check(firmware_translation()==0,"only a firmware stream routed by its own S2CR to a context with its MMU on reads through the firmware's tables");
	log_info("=== ARM SMMU self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu,"arm-smmu","ARM SMMU context self test",arm_smmu_selftest,SELFTEST_DEFAULT);
