#ifndef KERNEL_DRIVERS_SOC_IOMMU_ARM_SMMU_V3_H
#define KERNEL_DRIVERS_SOC_IOMMU_ARM_SMMU_V3_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#include "../arm-smmu-pgtable.h"

#define SMMUV3_IDR0                   0x000U
#define SMMUV3_IDR0_ST_LVL            (3U<<27)
#define SMMUV3_IDR0_ST_LVL_2          (1U<<27)
#define SMMUV3_IDR0_STALL_MODEL       (3U<<24)
#define SMMUV3_IDR0_STALL_MODEL_STALL (0U<<24)
#define SMMUV3_IDR0_STALL_MODEL_FORCE (2U<<24)
#define SMMUV3_IDR0_TTENDIAN          (3U<<21)
#define SMMUV3_IDR0_TTENDIAN_MIXED    (0U<<21)
#define SMMUV3_IDR0_TTENDIAN_LE       (2U<<21)
#define SMMUV3_IDR0_HYP               BIT(9)
#define SMMUV3_IDR0_TTF               (3U<<2)
#define SMMUV3_IDR0_TTF_AARCH64       (2U<<2)
#define SMMUV3_IDR0_S1P               BIT(1)
#define SMMUV3_IDR1                   0x004U
#define SMMUV3_IDR1_TABLES_PRESET     BIT(30)
#define SMMUV3_IDR1_QUEUES_PRESET     BIT(29)
#define SMMUV3_IDR1_REL               BIT(28)
#define SMMUV3_IDR1_CMDQS             (0x1fU<<21)
#define SMMUV3_IDR1_EVTQS             (0x1fU<<16)
#define SMMUV3_IDR1_SIDSIZE           0x3fU
#define SMMUV3_IDR3                   0x00cU
#define SMMUV3_IDR5                   0x014U
#define SMMUV3_IDR5_GRAN4K            BIT(4)
#define SMMUV3_IDR5_OAS               0x7U
#define SMMUV3_CR0                    0x020U
#define SMMUV3_CR0ACK                 0x024U
#define SMMUV3_CR0_CMDQEN             BIT(3)
#define SMMUV3_CR0_EVTQEN             BIT(2)
#define SMMUV3_CR0_SMMUEN             BIT(0)
#define SMMUV3_CR1                    0x028U
#define SMMUV3_CR1_TABLE_SH_ISH       (3U<<10)
#define SMMUV3_CR1_TABLE_OC_WB        (1U<<8)
#define SMMUV3_CR1_TABLE_IC_WB        (1U<<6)
#define SMMUV3_CR1_QUEUE_SH_ISH       (3U<<4)
#define SMMUV3_CR1_QUEUE_OC_WB        (1U<<2)
#define SMMUV3_CR1_QUEUE_IC_WB        (1U<<0)
#define SMMUV3_CR2                    0x02cU
#define SMMUV3_CR2_PTM                BIT(2)
#define SMMUV3_CR2_RECINVSID          BIT(1)
#define SMMUV3_GBPA                   0x044U
#define SMMUV3_GBPA_UPDATE            BIT(31)
#define SMMUV3_GBPA_ABORT             BIT(20)
#define SMMUV3_IRQ_CTRL               0x050U
#define SMMUV3_IRQ_CTRLACK            0x054U
#define SMMUV3_IRQ_EVTQ               BIT(2)
#define SMMUV3_IRQ_GERROR             BIT(0)
#define SMMUV3_GERROR                 0x060U
#define SMMUV3_GERRORN                0x064U
#define SMMUV3_GERROR_ERR_MASK        0x1fdU
#define SMMUV3_GERROR_SFM_ERR         BIT(8)
#define SMMUV3_GERROR_CMDQ_ERR        BIT(0)
#define SMMUV3_STRTAB_BASE            0x080U
#define SMMUV3_STRTAB_BASE_CFG        0x088U
#define SMMUV3_CMDQ_BASE              0x090U
#define SMMUV3_CMDQ_PROD              0x098U
#define SMMUV3_CMDQ_CONS              0x09cU
#define SMMUV3_EVTQ_BASE              0x0a0U
#define SMMUV3_EVTQ_PROD              0x0a8U
#define SMMUV3_EVTQ_CONS              0x0acU

#define SMMUV3_STRTAB_BASE_RA         BIT(62)
#define SMMUV3_STRTAB_ADDR_MASK       0x000ffffffffffffc0ULL
#define SMMUV3_STRTAB_CFG_2LVL        BIT(16)
#define SMMUV3_STRTAB_CFG_SPLIT       (8U<<6)
#define SMMUV3_STE_DWORDS             8U
#define SMMUV3_STE_SIZE               (SMMUV3_STE_DWORDS*sizeof(uint64_t))
#define SMMUV3_STE_VALID              BIT(0)
#define SMMUV3_STE_CFG_MASK           (7ULL<<1)
#define SMMUV3_STE_CFG_ABORT          (0ULL<<1)
#define SMMUV3_STE_CFG_S1             (5ULL<<1)
#define SMMUV3_STE_S1CTXPTR_MASK      0x000fffffffffffc0ULL
#define SMMUV3_STE_S1DSS_SSID0        2ULL
#define SMMUV3_STE_S1CIR_WBRA         (1ULL<<2)
#define SMMUV3_STE_S1COR_WBRA         (1ULL<<4)
#define SMMUV3_STE_S1CSH_ISH          (3ULL<<6)
#define SMMUV3_STE_S1STALLD           BIT(27)
#define SMMUV3_L1_SPAN                 9ULL
#define SMMUV3_L1_ADDR_MASK            0x000fffffffffffc0ULL
#define SMMUV3_STRTAB_SPLIT            8U
#define SMMUV3_L2_ENTRIES              BIT(SMMUV3_STRTAB_SPLIT)

#define SMMUV3_CD_VALID                BIT(31)
#define SMMUV3_CD_EPD1                 BIT(30)
#define SMMUV3_CD_AA64                 BIT(41)
#define SMMUV3_CD_R                    BIT(45)
#define SMMUV3_CD_A                    BIT(46)
#define SMMUV3_CD_ASET                 BIT(47)
#define SMMUV3_CD_TTB0_MASK            0x000ffffffffffff0ULL
#define SMMUV3_MAIR                    ARM_LPAE_MAIR

#define SMMUV3_Q_BASE_RWA              BIT(62)
#define SMMUV3_Q_BASE_ADDR_MASK        0x000ffffffffffffe0ULL
#define SMMUV3_Q_OVERFLOW              BIT(31)
#define SMMUV3_CMDQ_CONS_ERR           (0x7fU<<24)
#define SMMUV3_CMDQ_ERR_ILLEGAL        1U
#define SMMUV3_CMDQ_ERR_ABORT          2U
#define SMMUV3_CMDQ_ERR_ATC_TIMEOUT    3U
#define SMMUV3_CMDQ_OP_CFGI_STE        0x03U
#define SMMUV3_CMDQ_OP_CFGI_ALL        0x04U
#define SMMUV3_CMDQ_OP_TLBI_NH_ASID    0x11U
#define SMMUV3_CMDQ_OP_TLBI_EL2_ALL    0x20U
#define SMMUV3_CMDQ_OP_TLBI_NSNH_ALL   0x30U
#define SMMUV3_CMDQ_OP_RESUME           0x44U
#define SMMUV3_CMDQ_OP_SYNC            0x46U
#define SMMUV3_CMDQ_CFGI_LEAF          BIT(0)
#define SMMUV3_CMDQ_RESUME_ABORT       (2ULL<<12)
#define SMMUV3_CMDQ_SYNC_CS_SEV        (2ULL<<12)
#define SMMUV3_CMDQ_SYNC_MSH_ISH       (3ULL<<22)
#define SMMUV3_CMDQ_SYNC_MEMATTR_OIWB  (0xfULL<<24)
#define SMMUV3_CMDQ_ENT_DWORDS         2U
#define SMMUV3_EVTQ_ENT_DWORDS         4U
#define SMMUV3_MAX_IRQS                8U
#define SMMUV3_REG_SIZE                0xe00U

typedef struct smmuv3_queue{
	uint64_t*base;
	dma_addr_t dma;
	size_t bytes;
	uint32_t producer;
	uint32_t consumer;
	uint8_t log2_entries;
	uint8_t entry_dwords;
}smmuv3_queue;

typedef struct smmuv3_l2{
	uint64_t*stes;
	dma_addr_t dma;
}smmuv3_l2;

typedef struct smmuv3_stream{
	uint32_t sid;
	unsigned refs;
	struct smmuv3_stream*next;
}smmuv3_stream;

typedef struct smmuv3_attachment{
	device*consumer;
	uint32_t*sids;
	unsigned count;
	struct smmuv3_attachment*next;
}smmuv3_attachment;

typedef struct smmuv3_hw smmuv3_hw;
typedef struct smmuv3_domain{
	iommu_domain core;
	smmuv3_hw*hw;
	arm_lpae_pgtable table;
	uint64_t*context;
	dma_addr_t context_dma;
	uint64_t unmap_iova;
	size_t unmap_size;
	size_t unmap_done;
	unsigned allocation_refs;
	unsigned attach_refs;
	uint16_t asid;
}smmuv3_domain;

typedef struct smmuv3_test_ops{
	uint32_t(*read32)(void*context,uint32_t reg);
	void(*write32)(void*context,uint32_t reg,uint32_t value);
	void(*write64)(void*context,uint32_t reg,uint64_t value);
	int(*dma_alloc)(void*context,size_t size,void**cpu,dma_addr_t*dma);
	void(*dma_free)(void*context,size_t size,void*cpu,dma_addr_t dma);
	void(*dma_sync)(
		void*context,dma_addr_t dma,size_t size,dma_direction direction,
		bool for_cpu
	);
}smmuv3_test_ops;

struct smmuv3_hw{
	device*dev;
	uint8_t*base;
	uint8_t*page1;
	size_t size;
	size_t page1_offset;
	uint8_t sid_bits;
	uint8_t oas_encoding;
	uint64_t pa_mask;
	bool two_level;
	bool two_level_supported;
	bool hyp;
	bool stalls;
	bool stall_force;
	uint64_t*stream_table;
	dma_addr_t stream_dma;
	size_t stream_bytes;
	smmuv3_l2**l2_tables;
	unsigned l1_count;
	smmuv3_queue cmdq;
	/* Commands ever queued, under cmd_lock. */
	uint64_t cmd_count;
	smmuv3_queue evtq;
	mutex lock;
	spinlock cmd_lock;
	spinlock evt_lock;
	smmuv3_domain*shared_domain;
	smmuv3_stream*streams;
	smmuv3_attachment*attachments;
	clk**clocks;
	unsigned clock_count;
	unsigned irqs[SMMUV3_MAX_IRQS];
	unsigned irq_count;
	iommu_provider provider;
	const smmuv3_test_ops*test_ops;
	void*test_context;
};

extern uint32_t smmuv3_read(smmuv3_hw *hw,uint32_t reg);
extern void smmuv3_write(smmuv3_hw *hw,uint32_t reg,uint32_t value);
extern void smmuv3_writeq(smmuv3_hw *hw,uint32_t reg,uint64_t value);
extern uint32_t smmuv3_page1_read(smmuv3_hw *hw,uint32_t reg);
extern void smmuv3_page1_write(smmuv3_hw *hw,uint32_t reg,uint32_t value);
extern void*smmuv3_dma_alloc(smmuv3_hw *hw,size_t size,dma_addr_t *dma);
extern void smmuv3_dma_free(smmuv3_hw *hw,size_t size,void *cpu,dma_addr_t dma);
extern void smmuv3_dma_sync(
	smmuv3_hw *hw,dma_addr_t dma,size_t size,dma_direction direction,
	bool for_cpu
);
extern int smmuv3_page1_layout(uint64_t size,bool broken,size_t *offset);
extern int smmuv3_irq_layout(
	fdt tree,int node,unsigned indices[2],unsigned *count,bool *combined
);
extern bool smmuv3_sid_bits_valid(unsigned bits);
extern uint32_t smmuv3_cr1_config(void);
extern int smmuv3_write_sync(smmuv3_hw *hw,uint32_t reg,uint32_t ack,uint32_t value);
extern int smmuv3_update_gbpa(smmuv3_hw *hw,uint32_t set,uint32_t clear);
extern uint32_t smmuv3_queue_mask(const smmuv3_queue *queue);
extern uint32_t smmuv3_queue_entries(const smmuv3_queue *queue);
extern uint32_t smmuv3_queue_advance(const smmuv3_queue *queue,uint32_t pointer);
extern bool smmuv3_queue_full(
	const smmuv3_queue *queue,uint32_t producer,uint32_t consumer
);
extern bool smmuv3_queue_empty(uint32_t producer,uint32_t consumer);
extern bool smmuv3_queue_overflowed(uint32_t previous,uint32_t producer);
extern int smmuv3_queue_alloc(smmuv3_hw *hw,smmuv3_queue *queue,unsigned log2_entries,unsigned dwords);
extern void smmuv3_queue_free(smmuv3_hw *hw,smmuv3_queue *queue);
extern bool smmuv3_cmdq_recover_locked(smmuv3_hw *hw,uint32_t raw_cons);
extern int smmuv3_command(smmuv3_hw *hw,uint64_t word0,uint64_t word1,bool sync);
extern bool smmuv3_irq(unsigned irq,void*arg);
extern int smmuv3_cfgi_ste(smmuv3_hw *hw,uint32_t sid);
extern int smmuv3_flush_domain(smmuv3_domain *domain);
extern void smmuv3_flush_all(iommu_domain *core);
extern int smmuv3_lock(smmuv3_hw *hw);
extern void smmuv3_init_abort_stes(uint64_t *stes,unsigned count);
extern int smmuv3_alloc_stream_table(smmuv3_hw *hw);
extern void smmuv3_free_stream_table(smmuv3_hw *hw);
extern uint64_t*smmuv3_test_get_ste(smmuv3_hw *hw,uint32_t sid);
extern int smmuv3_test_set_stream(smmuv3_domain *domain,uint32_t sid);
extern int smmuv3_test_put_stream(smmuv3_hw *hw,uint32_t sid);
extern int smmuv3_unmap_pending_begin(
	smmuv3_domain *domain,uint64_t iova,size_t size,size_t done
);
extern size_t smmuv3_unmap_pending_finish(smmuv3_domain *domain,int flush_error);
extern int smmuv3_hw_disable(smmuv3_hw *hw);
extern void smmuv3_release_irqs(smmuv3_hw *hw);
extern int smmuv3_setup_irqs(smmuv3_hw *hw);
extern void smmuv3_release_clocks(smmuv3_hw *hw);
extern int smmuv3_prepare_clocks(smmuv3_hw *hw);
extern const iommu_ops smmuv3_ops;

#endif
