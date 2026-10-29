/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_STMMAC_H
#define _AUX_STMMAC_H

#include<defines.h>
#include <assert.h>
#include <errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include <endian.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/soc/dma.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/net/mdio.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/phy.h>
#include<kernel/net/netdevice.h>
#include<kernel/soc/reset.h>

#define STMMAC_RX_RING_SIZE 512U
#define STMMAC_TX_RING_SIZE 64U
#define STMMAC_BUFFER_SIZE  2048U
#define STMMAC_RX_POLL_BUDGET 64U
#define STMMAC_MDIO_TIMEOUT 100000U

#define STMMAC_IRQ_RX    BIT(0)
#define STMMAC_IRQ_TX    BIT(1)
#define STMMAC_IRQ_FATAL BIT(2)
#define STMMAC_IRQ_EVENT BIT(3)
#define STMMAC_IRQ_ALL \
	(STMMAC_IRQ_RX | STMMAC_IRQ_TX | STMMAC_IRQ_FATAL | STMMAC_IRQ_EVENT)
#define STMMAC_MAX_IRQS 3U

typedef struct stmmac_desc{
	uint32_t des0;
	uint32_t des1;
	uint32_t des2;
	uint32_t des3;
} __attribute__((aligned(16))) stmmac_desc;

static_assert(sizeof(stmmac_desc) == 16, "invalid stmmac descriptor size");

static inline bool stmmac_coalesce_interrupt(unsigned int index,
						unsigned int frames)
{
	return !frames || (index + 1U) % frames == 0;
}

#define STMMAC_RX_LAST BIT(0)
#define STMMAC_RX_ERROR BIT(1)
#define STMMAC_RX_CONTEXT BIT(2)

struct stmmac_rx_status {
	size_t length;
	uint32_t flags;
};

struct stmmac_desc_ops {
	/* Tables outlive probe/remove; DMA spans and TX lengths are prechecked. */
	unsigned int address_bits;
	size_t rx_buffer_size, tx_max_size;
	void (*init_rx)(stmmac_desc *desc, dma_addr_t address, bool last,
			bool interrupt);
	void (*init_tx)(stmmac_desc *desc, dma_addr_t address, bool last);
	void (*prepare_tx)(stmmac_desc *desc, dma_addr_t address, size_t length,
			   bool last, bool interrupt);
	bool (*owned)(const stmmac_desc *desc);
	void (*rx_status)(const stmmac_desc *desc,
			  struct stmmac_rx_status *status);
	bool (*tx_error)(const stmmac_desc *desc);
};

typedef struct stmmac_buffer{
	uint8_t*cpu;
	dma_addr_t dma;
	dma_addr_t hw;
	bool cpu_coherent;
}stmmac_buffer;

typedef struct stmmac_priv stmmac_priv;
typedef struct stmmac_hw_ops stmmac_hw_ops;
typedef struct stmmac_platform_data stmmac_platform_data;

struct stmmac_irq_resource {
	unsigned int irq;
	irq_type type;
	uint32_t causes;
};

struct stmmac_resources {
	void *base;
	size_t length;
	uint64_t physical, dma_mask;
	device *dma_dev;
	of_node firmware;
	const uint8_t *mac_address;
	struct stmmac_irq_resource irqs[STMMAC_MAX_IRQS];
	unsigned int irq_count;
	/* Encode a complete contiguous span; DMA ownership always retains D. */
	int (*encode_dma)(void *context, dma_addr_t address, size_t length,
			  dma_addr_t *out);
	void *encode_context;
};

struct stmmac_irq_context {
	stmmac_priv *priv;
	struct stmmac_irq_resource resource;
	bool claimed;
};

struct stmmac_dma_config {
	uint32_t tx_fifo_size, rx_fifo_size;
	unsigned int pbl, rx_write_requests;
	unsigned int rx_watchdog, rx_coal_frames;
	unsigned int tx_coal_frames;
	unsigned int axi_read_requests, axi_write_requests;
	uint32_t axi_burst_mask;
	bool pblx8;
};

struct stmmac_hw_ops{
	const char*name;
	bool descriptor_v4;
	const struct stmmac_desc_ops *descs;
	bool dma_64bit;
	bool tail_32bit;
	bool rx_tail_next;
	size_t min_mmio_size;
	int(*reset)(stmmac_priv*priv);
	int(*init)(stmmac_priv*priv);
	void(*start)(stmmac_priv*priv);
	int (*start_checked)(stmmac_priv *priv);
	void(*stop)(stmmac_priv*priv);
	int (*quiesce)(stmmac_priv *priv);
	void(*kick_tx)(stmmac_priv*priv,dma_addr_t tail);
	void(*kick_rx)(stmmac_priv*priv,dma_addr_t tail);
	uint32_t(*irq_status)(stmmac_priv*priv);
	uint32_t (*irq_status_masked)(stmmac_priv *priv, uint32_t causes);
	void (*rx_irq_enable)(stmmac_priv *priv, bool enable);
	void(*set_mac)(stmmac_priv*priv,const uint8_t mac[6]);
	void(*set_filter)(stmmac_priv*priv,uint32_t flags);
	void(*set_link)(stmmac_priv*priv,int speed,int duplex);
	int(*mdio_read)(stmmac_priv*priv,int addr,int reg);
	int(*mdio_write)(stmmac_priv*priv,int addr,int reg,uint16_t value);
	int (*mdio_read_c45)(stmmac_priv *priv, int addr, int devad,
			     uint16_t reg);
	int (*mdio_write_c45)(stmmac_priv *priv, int addr, int devad,
			      uint16_t reg, uint16_t value);
	int (*set_link_checked)(stmmac_priv *priv, int speed, int duplex);
};

struct stmmac_platform_data{
	const stmmac_hw_ops*ops;
	int(*setup)(stmmac_priv*priv);
	/* Restore platform state after HW reset, before DMA/MDIO; positive errno. */
	int(*post_reset)(stmmac_priv*priv);
	int(*fix_mac_speed)(stmmac_priv*priv,int speed);
	int(*teardown)(stmmac_priv*priv);
	void(*cleanup)(stmmac_priv*priv);
	void*private;
	const struct stmmac_dma_config *dma_config;
	uint64_t csr_clock_rate;
};

struct stmmac_priv{
	device*dev;
	device *dma_dev;
	uint8_t*base;
	size_t mmio_size;
	fdt firmware_tree;
	of_node firmware;
	uint64_t physical, dma_mask;
	int (*encode_dma)(void *context, dma_addr_t address, size_t length,
			  dma_addr_t *out);
	void *encode_context;
	uint8_t initial_mac[6];
	bool mac_supplied;
	int io_error;
	const stmmac_platform_data*plat;
	const stmmac_hw_ops*hw;
	const struct stmmac_desc_ops *descs;
	net_device*netdev;
	clk*clock;
	reset_control*reset;
	mii_bus*mdiobus;
	phy_device*phydev;
	stmmac_desc*rx_desc;
	stmmac_desc*tx_desc;
	dma_addr_t rx_desc_dma;
	dma_addr_t tx_desc_dma;
	dma_addr_t rx_desc_hw, tx_desc_hw;
	bool rx_desc_coherent, tx_desc_coherent;
	stmmac_buffer rx_buf[STMMAC_RX_RING_SIZE];
	stmmac_buffer tx_buf[STMMAC_TX_RING_SIZE];
	unsigned rx_cur;
	unsigned tx_head;
	unsigned tx_tail;
	unsigned tx_used;
	unsigned irq;
	irq_type irq_type;
	spinlock state_lock;
	mutex link_lock;
	wait_queue rx_wait;
	task*rx_worker;
	void*glue;
	bool clock_enabled;
	bool opened;
	bool rx_pending;
	bool rx_irq_masked;
	bool rx_active;
	bool rx_discarding;
	bool stopping;
	bool initialized, removing, hw_active, platform_resources;
	struct stmmac_irq_context irqs[STMMAC_MAX_IRQS];
	unsigned int irq_count;
};

extern int stmmac_probe(device*dev,const stmmac_platform_data*plat);
/* The provider retains mappings and identities until remove succeeds. */
extern int stmmac_probe_resources(device *dev, const stmmac_platform_data *plat,
				  const struct stmmac_resources *resources);
extern int stmmac_remove(device*dev);
extern const stmmac_hw_ops stmmac_dwmac1000_ops;
extern const stmmac_hw_ops stmmac_dwmac4_ops;
extern const stmmac_hw_ops stmmac_sun8i_ops;
extern const stmmac_hw_ops stmmac_dwxgmac2_ops;
extern const struct stmmac_desc_ops stmmac_legacy_desc_ops;
extern const struct stmmac_desc_ops stmmac_v4_desc_ops;
extern const struct stmmac_desc_ops stmmac_xgmac_desc_ops;

static inline const struct stmmac_desc_ops *
stmmac_descriptor_ops(const stmmac_hw_ops *hw)
{
	return hw->descs	 ? hw->descs :
	       hw->descriptor_v4 ? &stmmac_v4_desc_ops :
				   &stmmac_legacy_desc_ops;
}

static inline uint32_t stmmac_read(stmmac_priv*priv,unsigned reg){
	if ((reg & 3U) || reg > priv->mmio_size || 4 > priv->mmio_size - reg) {
		__atomic_store_n(&priv->io_error, EFAULT, __ATOMIC_RELEASE);
		return UINT32_MAX;
	}
	return mmio_read32(priv->base+reg);
}

static inline void stmmac_write(stmmac_priv*priv,unsigned reg,uint32_t value){
	if ((reg & 3U) || reg > priv->mmio_size || 4 > priv->mmio_size - reg) {
		__atomic_store_n(&priv->io_error, EFAULT, __ATOMIC_RELEASE);
		return;
	}
	mmio_write32(priv->base+reg,value);
}

#endif
