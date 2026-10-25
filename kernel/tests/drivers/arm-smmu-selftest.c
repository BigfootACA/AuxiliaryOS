/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/iommu/arm-smmu/arm-smmu.h"
#include<kernel/tests/selftest.h>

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
	uint64_t rw_pte, ro_pte;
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
		r = arm_smmu_test_leaf(&table, iova, &rw_pte);
		if (r)
			goto destroy;
		r = arm_smmu_test_leaf(&table, iova + page_size, &ro_pte);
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
			(rw_pte&xn)!=xn||(ro_pte&xn)!=xn||
			((rw_pte>>2)&7)!=1||((ro_pte>>2)&7)!=0||
			arm_lpae_iova_to_phys(&table,iova+123)!=rw_phys+123||
			arm_lpae_iova_to_phys(&table,iova+page_size+456)!=ro_phys+456
		){
			r = EIO;
			goto destroy;
		}
		if(
			arm_lpae_unmap(&table,iova,2*page_size)!=2*page_size||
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


static int arm_smmu_block_selftest(void)
{
	arm_lpae_pgtable table;
	device dev = { 0 };
	const unsigned int prot = IOMMU_READ | IOMMU_WRITE | IOMMU_NOEXEC;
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
	    arm_lpae_unmap(&table, 0, 3 * block) != 3 * block ||
	    arm_lpae_map(&table, 0, 0x10000000, block, prot | IOMMU_PAGE_ONLY) ||
	    arm_lpae_unmap(&table, 0, PAGE_SIZE) != PAGE_SIZE ||
	    arm_lpae_iova_to_phys(&table, PAGE_SIZE) != 0x10000000 + PAGE_SIZE ||
	    arm_lpae_unmap(&table, PAGE_SIZE, block - PAGE_SIZE) != block - PAGE_SIZE)
		r = EIO;
destroy:
	arm_lpae_pgtable_destroy(&table);
	return r;
}

static int arm_smmu_selftest(void){
	unsigned passed=0,failed=0;
	const arm_smmu_profile qcom = {.qcom = true};
	const arm_smmu_profile legacy = {.s2cr_shcfg = true};
	arm_smmu_hw hw = {.profile = &qcom};
	uint8_t *registers = zalloc(PAGE_SIZE);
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
	check(smmu_fault_status(0x400U)==0,"ignore implementation-defined non-fault FSR bits");
	check(
		smmu_fault_status(0x40000402U)==(SMMU_FSR_SS|SMMU_FSR_TF),
		"retain defined translation and stalled fault status bits"
	);
	check(registers != NULL, "allocate isolated SMMU register storage");
	if (registers) {
		hw.base = registers;
		smmu_write_bypass(&hw, 0);
		check(smmu_read(&hw, SMMU_GR0_S2CR(0)) == 0x10000U,
		      "Qualcomm bypass excludes the legacy shareability field");
		hw.qcom_bypass_quirk = true;
		hw.bypass_context_bank = 82;
		smmu_write_bypass(&hw, 0);
		check(smmu_read(&hw, SMMU_GR0_S2CR(0)) == 82U,
		      "Qualcomm emulated bypass selects only its reserved context");
		hw.profile = &legacy;
		hw.qcom_bypass_quirk = false;
		smmu_write_bypass(&hw, 0);
		check(smmu_read(&hw, SMMU_GR0_S2CR(0)) == 0x10300U,
		      "legacy stream mappings retain non-shareable configuration");
		free(registers);
	}
	check(arm_smmu_pgtable_selftest()==0,"stage-1 DMA permissions and nonidentity RAM translations");
	check(arm_smmu_block_selftest()==0,"large leaves, rollback and page-table reuse");
	log_info("=== ARM SMMU self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_smmu,"arm-smmu","ARM SMMU context self test",arm_smmu_selftest,SELFTEST_DEFAULT);
