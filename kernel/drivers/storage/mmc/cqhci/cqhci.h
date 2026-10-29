/* SPDX-License-Identifier: GPL-2.0 */
/* Command queue host controller interface core. */
#ifndef _KERNEL_STORAGE_CQHCI_H
#define _KERNEL_STORAGE_CQHCI_H
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>

/* registers */
#define CQHCI_VER			0x00U
#define CQHCI_CAP			0x04U
#define CQHCI_CFG			0x08U
#define CQHCI_CTL			0x0cU
#define CQHCI_IS			0x10U
#define CQHCI_ISTE			0x14U
#define CQHCI_ISGE			0x18U
#define CQHCI_TDLBA			0x20U
#define CQHCI_TDLBAU			0x24U
#define CQHCI_TDBR			0x28U
#define CQHCI_TCN			0x2cU
#define CQHCI_SSC2			0x44U

#define CQHCI_CAP_CS			BIT(28)
#define CQHCI_CCAP			0x100U
#define CQHCI_CRYPTOCAP			0x104U
#define CQHCI_CRYPTO_ALG_AES_XTS	0U
#define CQHCI_CRYPTO_KEY_SIZE_256	3U
/* Crypto fields in the upper task descriptor word. */
#define CQHCI_CRYPTO_ENABLE		(UINT64_C(1)<<47)
#define CQHCI_CRYPTO_KEYSLOT(x)		((uint64_t)((x)&0xffU)<<32)
#define CQHCI_CRYPTO_DUN(x)		((uint64_t)(x)&UINT64_C(0xffffffff))
#define CQHCI_CAP_TASK_DESC_SZ_128	BIT(0)
#define CQHCI_CFG_DCMD			BIT(12)
#define CQHCI_CFG_TASK_DESC_SZ		BIT(8)
#define CQHCI_CFG_ENABLE		BIT(0)
#define CQHCI_CTL_CLEAR_ALL_TASKS	BIT(8)
#define CQHCI_CTL_HALT			BIT(0)
#define CQHCI_IS_HAC			BIT(0)
#define CQHCI_IS_TCC			BIT(1)
#define CQHCI_IS_RED			BIT(2)
#define CQHCI_IS_TCL			BIT(3)
#define CQHCI_IS_GCE			BIT(4)
#define CQHCI_IS_ICCE			BIT(5)
#define CQHCI_IS_MASK			(CQHCI_IS_TCC|CQHCI_IS_RED| \
					 CQHCI_IS_GCE|CQHCI_IS_ICCE)
#define CQHCI_VENDOR_CFG1		0xa00U
#define CQHCI_VENDOR_DIS_RST_ON_CQ_EN	(BIT(13)|BIT(14))

/* task descriptor attribute fields */
#define CQHCI_VALID(x)			(((x)&1U)<<0)
#define CQHCI_END(x)			(((x)&1U)<<1)
#define CQHCI_INT(x)			(((x)&1U)<<2)
#define CQHCI_ACT(x)			(((x)&7U)<<3)
#define CQHCI_DATA_DIR(x)		(((x)&1U)<<12)
#define CQHCI_PRIORITY(x)		(((x)&1U)<<13)
#define CQHCI_QBAR(x)			(((x)&1U)<<14)
#define CQHCI_REL_WRITE(x)		(((x)&1U)<<15)
#define CQHCI_BLK_COUNT(x)		(((x)&0xffffU)<<16)
#define CQHCI_BLK_ADDR(x)		(((x)&0xffffffffULL)<<32)

/* transfer descriptor fields */
#define CQHCI_DAT_LENGTH(x)		(((x)&0xffffU)<<16)

#define CQHCI_MAX_SLOTS			32U
#define CQHCI_DCMD_SLOT			31U
/* The timer block needs a 16-byte transfer descriptor unless the host quirk
 * selects the legacy 12-byte entry. */
#define CQHCI_MIN_TRANS_DESC_LEN	8U

typedef struct mmc_crypto_ctx mmc_crypto_ctx;
typedef struct cqhci_host cqhci_host;
typedef struct cqhci_ops cqhci_ops;
typedef struct cqhci_slot cqhci_slot;
typedef struct cqhci_config cqhci_config;
typedef struct cqhci_segment cqhci_segment;

struct cqhci_segment{
	dma_addr_t addr;
	size_t length;
};

struct cqhci_config{
	unsigned slots;
	unsigned depth;
	unsigned max_segs;
	bool dma64;
	bool short_trans_desc;
};

struct cqhci_ops{
	void*(*alloc)(cqhci_host*,size_t,dma_addr_t*);
	void(*free)(cqhci_host*,size_t,void*,dma_addr_t);
	void(*write)(cqhci_host*,unsigned,uint32_t);
	uint32_t(*read)(cqhci_host*,unsigned);
	int(*host_enable)(cqhci_host*);
	void(*host_disable)(cqhci_host*,bool recovery);
};

struct cqhci_slot{
	void*cookie;
	unsigned flags;
};

#define CQHCI_SLOT_ALLOCATED	BIT(0)
#define CQHCI_SLOT_COMPLETED	BIT(1)

struct cqhci_host{
	device*dev;
	uint8_t*base;
	size_t length;
	const cqhci_ops*ops;
	unsigned num_slots;
	unsigned qdepth;
	unsigned max_segs;
	bool dma64;
	bool short_trans_desc;
	bool enabled;
	bool halted;
	bool busy;
	bool recovery_halt;
	uint32_t caps;
	unsigned task_desc_len;
	unsigned link_desc_len;
	unsigned trans_desc_len;
	unsigned slot_sz;
	uint8_t*desc;
	dma_addr_t desc_dma;
	size_t desc_size;
	uint8_t*trans;
	dma_addr_t trans_dma;
	size_t trans_size;
	cqhci_slot slot[CQHCI_MAX_SLOTS];
	unsigned qcnt;
};

extern int cqhci_init(cqhci_host*,device*,uint8_t*,size_t,
		      const cqhci_config*,const cqhci_ops*);
extern void cqhci_release(cqhci_host*);
extern int cqhci_enable(cqhci_host*,bool dcmd);
extern void cqhci_disable(cqhci_host*);
extern uint32_t cqhci_readl(cqhci_host*,unsigned);
extern void cqhci_writel(cqhci_host*,uint32_t,unsigned);
extern int cqhci_tag_alloc(cqhci_host*,void*,unsigned*);
extern void cqhci_tag_free(cqhci_host*,unsigned);
extern int cqhci_prepare_transfer(cqhci_host*,unsigned,
				  const cqhci_segment*,unsigned,
				  uint32_t blocks,uint32_t block_addr,
				  bool write,bool interrupt);
extern int cqhci_submit(cqhci_host*,unsigned);
extern int cqhci_set_crypto_desc(cqhci_host*,unsigned,
				 const mmc_crypto_ctx*);
extern int cqhci_complete(cqhci_host*,unsigned);
extern void cqhci_set_busy(cqhci_host*,bool);
extern int cqhci_irq(cqhci_host*,bool cmd_error,bool data_error);
extern bool cqhci_halted(cqhci_host*);
extern int cqhci_halt(cqhci_host*,unsigned timeout_ms);
extern int cqhci_unhalt(cqhci_host*);
extern int cqhci_clear_tasks(cqhci_host*,unsigned timeout_ms);
extern int cqhci_recover(cqhci_host*,unsigned halt_timeout_ms,
			 unsigned clear_timeout_ms);
extern unsigned cqhci_legacy_desc_len(const cqhci_host*);
extern uint8_t*cqhci_task_desc(cqhci_host*,unsigned);
extern uint8_t*cqhci_trans_desc(cqhci_host*,unsigned);
extern dma_addr_t cqhci_trans_dma(cqhci_host*,unsigned);
#endif
