// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "stmmac-xgmac-test"
#include "../../drivers/net/ethernet/stmmac/dwxgmac2/dwxgmac2.h"
#include <kernel/tests/selftest.h>

struct xgmac_test {
	stmmac_priv priv;
	stmmac_platform_data platform;
	struct stmmac_dma_config config;
	phy_device phy;
	stmmac_desc rings[2];
	unsigned int kicks;
	dma_addr_t tail;
	bool inject;
	uint32_t words[XGMAC_MMIO_SIZE / 4 + 2];
	unsigned int checks;
};

static void xgmac_poll_tail(stmmac_priv *priv, dma_addr_t tail)
{
	struct xgmac_test *test = priv->glue;

	test->kicks++;
	test->tail = tail;
}

static void xgmac_poll_irq(stmmac_priv *priv, bool enable)
{
	struct xgmac_test *test = priv->glue;

	dwxgmac_rx_irq_enable(priv, enable);
	if (enable && test->inject) {
		test->inject = false;
		priv->rx_desc[priv->rx_cur].des3 = htole32(BIT(30));
	}
}

static uint32_t *xgmac_register(struct xgmac_test *test, unsigned int reg)
{
	return &test->words[1 + reg / 4];
}

static void xgmac_seed(struct xgmac_test *test)
{
	unsigned int checks = test->checks;
	stmmac_priv *priv = &test->priv;

	memzero(test, sizeof(*test));
	test->checks = checks;
	test->config = (struct stmmac_dma_config) {
		.tx_fifo_size = 8192,
		.rx_fifo_size = 32768,
		.pbl = 32,
		.rx_write_requests = 3,
		.pblx8 = true,
	};
	test->platform = (stmmac_platform_data) {
		.ops = &stmmac_dwxgmac2_ops,
		.dma_config = &test->config,
		.csr_clock_rate = 125000000,
	};
	priv->plat = &test->platform;
	priv->hw = &stmmac_dwxgmac2_ops;
	priv->descs = &stmmac_xgmac_desc_ops;
	priv->base = (uint8_t *)&test->words[1];
	priv->mmio_size = XGMAC_MMIO_SIZE;
	priv->irq_count = 3;
	priv->irqs[0].resource.causes = STMMAC_IRQ_RX;
	priv->irqs[1].resource.causes = STMMAC_IRQ_TX;
	priv->irqs[2].resource.causes = STMMAC_IRQ_EVENT | STMMAC_IRQ_FATAL;
	priv->rx_desc = &test->rings[0];
	priv->tx_desc = &test->rings[1];
	priv->rx_desc_hw = UINT64_C(0x1010000000);
	priv->tx_desc_hw = UINT64_C(0x1010001000);
	priv->phydev = &test->phy;
	test->phy.interface = PHY_INTERFACE_MODE_SGMII;
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++)
		priv->rx_buf[i].hw = UINT64_C(0x1020000000) + i * 4096U;
	for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++)
		priv->tx_buf[i].hw = UINT64_C(0x1030000000) + i * 4096U;
	spinlock_init(&priv->state_lock);
	mutex_init(&priv->link_lock, "xgmac-test-link");
	priv->rx_wait = (wait_queue)wait_queue_initiator("xgmac-test-rx");
	*xgmac_register(test, XGMAC_VERSION) = 0x31;
	*xgmac_register(test, XGMAC_HW_FEATURE1) = (1U << 14) | (9U << 6) | 9;
	test->words[0] = 0xbadcafe1;
	test->words[ARRAY_SIZE(test->words) - 1] = 0xbadcafe2;
}

static bool xgmac_check(struct xgmac_test *test, bool success,
			 const char *message)
{
	test->checks++;
	if (!success)
		log_error("FAIL: %s", message);
	return success;
}

#define require(condition, message) \
	do { \
		if (!xgmac_check(test, condition, message)) \
			goto out; \
	} while (0)

static int xgmac_run(unsigned int mode, unsigned int *checks)
{
	struct xgmac_test *test = zalloc(sizeof(*test));
	const stmmac_hw_ops *ops = &stmmac_dwxgmac2_ops;
	stmmac_priv *priv;
	int r = EIO;

	if (!test)
		return ENOMEM;
	xgmac_seed(test);
	priv = &test->priv;
	if (mode == 0) {
		require(ops->descs == &stmmac_xgmac_desc_ops &&
			ops->tail_32bit && ops->dma_64bit &&
			ops->min_mmio_size == XGMAC_MMIO_SIZE &&
			ops->start_checked && ops->quiesce && ops->set_link_checked,
			"backend selects XGMAC format and checked lifetime operations");
		require(!ops->init(priv), "explicit FIFO and DMA configuration initializes");
		const unsigned int regs[] = {
			XGMAC_DMA_TX_BASE_HIGH, XGMAC_DMA_TX_BASE_LOW,
			XGMAC_DMA_RX_BASE_HIGH, XGMAC_DMA_RX_BASE_LOW,
			XGMAC_DMA_TX_TAIL, XGMAC_DMA_RX_TAIL,
			XGMAC_DMA_TX_RING_LEN, XGMAC_DMA_RX_RING_LEN,
			XGMAC_DMA_SYSBUS, XGMAC_DMA_MODE, XGMAC_DMA_CHANNEL,
			XGMAC_DMA_TX_CONTROL, XGMAC_DMA_RX_CONTROL,
			XGMAC_MTL_TXQ_OPMODE, XGMAC_MTL_RXQ_OPMODE,
			XGMAC_DMA_INT_ENABLE, XGMAC_INT_ENABLE,
			XGMAC_RXQ_CTRL0, XGMAC_RXQ_CTRL1, XGMAC_RXQ_CTRL2,
		};
		const uint32_t expected[] = {
			0x10, 0x10001000, 0x10, 0x10000000,
			0x10001000, 0x10002000, 63, 0x030001ff,
			0x1800, 0x1000, 0x10000, 0x200010, 0x201000,
			0x1f000a, 0x7f0020, 0, 0, 2, 0x8000, 0xff,
		};

		static_assert(ARRAY_SIZE(regs) == ARRAY_SIZE(expected));
		for (unsigned int i = 0; i < ARRAY_SIZE(regs); i++)
			require(*xgmac_register(test, regs[i]) == expected[i],
				"register layout uses encoded addresses, bounded FIFOs and level completions");
		require(!(*xgmac_register(test, XGMAC_RX_CONFIG) &
			  (XGMAC_RX_CST | XGMAC_RX_ACS | XGMAC_RX_IPC |
			   XGMAC_RX_JE | XGMAC_RX_ENABLE)),
			"RX preserves FCS and disables unimplemented packet offloads");
	} else if (mode == 1) {
		require(!ops->init(priv) && !ops->start_checked(priv),
			"checked start enables the MAC and DMA channel");
		require((*xgmac_register(test, XGMAC_TX_CONFIG) & XGMAC_TX_ENABLE) &&
			(*xgmac_register(test, XGMAC_RX_CONFIG) & XGMAC_RX_ENABLE) &&
			(*xgmac_register(test, XGMAC_DMA_TX_CONTROL) & XGMAC_DMA_START) &&
			(*xgmac_register(test, XGMAC_DMA_RX_CONTROL) & XGMAC_DMA_START) &&
			*xgmac_register(test, XGMAC_DMA_INT_ENABLE) == XGMAC_DMA_IRQ_MASK,
			"channel controls and IRQ sources match started state");
		priv->hw_active = priv->opened = true;
		require(!stmmac_quiesce(priv) && !priv->hw_active && !priv->opened,
			"native common stop accepts idle hardware and closes software admission");
		require(!*xgmac_register(test, XGMAC_DMA_INT_ENABLE) &&
			!(*xgmac_register(test, XGMAC_DMA_TX_CONTROL) & XGMAC_DMA_START) &&
			!(*xgmac_register(test, XGMAC_DMA_RX_CONTROL) & XGMAC_DMA_START),
			"quiescence disables interrupts and both DMA engines");
	} else if (mode == 2) {
		const unsigned int regs[] = {
			XGMAC_DMA_DEBUG0, XGMAC_DMA_DEBUG0,
			XGMAC_DMA_DEBUG0, XGMAC_DMA_DEBUG0,
			XGMAC_DMA_DEBUG_TX, XGMAC_DMA_DEBUG_RX,
		};
		const uint32_t busy[] = { 1, 2, 0x100, 0x1000, 1, 1 };

		for (unsigned int i = 0; i < ARRAY_SIZE(regs); i++) {
			xgmac_seed(test);
			require(!ops->init(priv) && !ops->start_checked(priv),
				"busy-stop fixture starts the actual backend");
			*xgmac_register(test, regs[i]) = busy[i];
			priv->hw_active = priv->opened = true;
			require(stmmac_quiesce(priv) == ETIMEDOUT &&
				priv->hw_active && !priv->opened &&
				priv->rx_desc == &test->rings[0] &&
				priv->tx_desc == &test->rings[1],
				"busy AXI or descriptor FSM retains hardware and exact ring ownership");
			*xgmac_register(test, regs[i]) = 0;
			require(!stmmac_quiesce(priv) && !priv->hw_active,
				"hardware idle permits the same retained stop to finish");
		}
	} else if (mode == 3) {
		require(ops->reset(priv) == ETIMEDOUT &&
			(*xgmac_register(test, XGMAC_DMA_MODE) & XGMAC_DMA_SWR),
			"RAM has no reset completion and cannot report a false reset pass");
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = 0x76543210;
		require(ops->quiesce(priv) == ETIMEDOUT &&
			*xgmac_register(test, XGMAC_DMA_INT_ENABLE) == 0x76543210,
			"pending all-clock reset prevents further hardware programming");
		*xgmac_register(test, XGMAC_DMA_MODE) = 0;
		require(!ops->quiesce(priv), "simulated reset completion permits idle stop");
	} else if (mode == 4) {
		for (unsigned int i = 0; i < 22; i++) {
			xgmac_seed(test);
			if (i == 0)
				test->config.pbl = 0;
			if (i == 1)
				test->config.pbl = 33;
			if (i == 2)
				test->config.rx_write_requests = 4;
			if (i == 3)
				test->config.rx_fifo_size = 512;
			if (i == 4)
				test->config.tx_fifo_size = 8193;
			if (i == 5)
				test->config.rx_fifo_size = 131072;
			if (i == 6)
				priv->rx_desc_hw = UINT64_C(0x10fffffc00);
			if (i == 7)
				priv->tx_desc_hw++;
			if (i == 8)
				priv->rx_buf[63].hw = (UINT64_C(1) << 40) - 1024;
			if (i == 9)
				priv->tx_buf[63].hw = UINT64_MAX;
			if (i == 10)
				priv->rx_desc_hw = UINT64_MAX;
			if (i == 11)
				*xgmac_register(test, XGMAC_HW_FEATURE1) = UINT32_MAX;
			if (i == 12)
				test->config.pbl = 3;
			if (i == 13)
				priv->irq_count = 2;
			if (i == 14)
				test->config.rx_watchdog = 256;
			if (i == 15)
				test->config.rx_coal_frames = STMMAC_RX_RING_SIZE + 1;
			if (i == 16)
				test->config.rx_coal_frames = 32;
			if (i == 17)
				test->config.axi_read_requests = 65;
			if (i == 18)
				test->config.axi_write_requests = 65;
			if (i == 19)
				test->config.axi_burst_mask = 1;
			if (i == 20)
				test->config.axi_burst_mask = 0x100;
			if (i == 21)
				test->config.tx_coal_frames = STMMAC_TX_RING_SIZE + 1;
			*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = 0x11223344;
			require(ops->init(priv) != 0 &&
				*xgmac_register(test, XGMAC_DMA_INT_ENABLE) == 0x11223344 &&
				!*xgmac_register(test, XGMAC_DMA_RX_BASE_HIGH),
				"invalid config or full DMA span fails before programming hardware");
		}
	} else if (mode == 5) {
		require(!ops->init(priv), "40-bit hardware accepts translated DMA above 32 bits");
		*xgmac_register(test, XGMAC_HW_FEATURE1) &= ~(3U << 14);
		require(ops->init(priv) == ERANGE,
			"32-bit hardware rejects high encoded addresses");
		priv->rx_desc_hw = 0x10000000;
		priv->tx_desc_hw = 0x10001000;
		for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++)
			priv->rx_buf[i].hw &= UINT32_MAX;
		for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++)
			priv->tx_buf[i].hw &= UINT32_MAX;
		require(!ops->init(priv), "32-bit hardware accepts low encoded spans");
		*xgmac_register(test, XGMAC_HW_FEATURE1) |= 2U << 14;
		priv->rx_buf[0].hw = (UINT64_C(1) << 48) - STMMAC_BUFFER_SIZE;
		require(!ops->init(priv),
			"48-bit hardware accepts the final complete packet buffer");
		priv->rx_buf[0].hw++;
		require(ops->init(priv) == ERANGE,
			"48-bit packet buffer cannot cross the hardware limit");
		xgmac_seed(test);
		priv->irq_count = 1;
		priv->irqs[0].resource.causes = STMMAC_IRQ_ALL;
		require(!ops->init(priv) && !*xgmac_register(test, XGMAC_DMA_MODE),
			"one IRQ uses combined completion mode");
	} else if (mode == 6) {
		require(!ops->init(priv) && !ops->start_checked(priv), "IRQ fixture starts");
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_TI | XGMAC_DMA_RI |
			XGMAC_DMA_NIS | BIT(5);
		require(ops->irq_status_masked(priv, STMMAC_IRQ_RX) == STMMAC_IRQ_RX &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == XGMAC_DMA_RI,
			"RX acknowledgment writes exclude TX and reserved status bits");
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_TI | XGMAC_DMA_RI |
			XGMAC_DMA_NIS;
		require(ops->irq_status_masked(priv, STMMAC_IRQ_TX) == STMMAC_IRQ_TX &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == XGMAC_DMA_TI,
			"TX acknowledgment writes exclude RX status");
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = XGMAC_DMA_NIS;
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_RI | XGMAC_DMA_NIS;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_ALL) &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == XGMAC_DMA_NIS,
			"disabled packet sources cannot consume their pending status");
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = XGMAC_DMA_RI;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_ALL),
			"packet enable alone cannot bypass a disabled normal summary");
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = 0;
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_FBE | XGMAC_DMA_AIS;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_ALL),
			"a disabled abnormal summary cannot report fatal status");
		const uint32_t disabled[] = { XGMAC_DMA_FBE, XGMAC_DMA_TI, XGMAC_DMA_RBU };

		for (unsigned int i = 0; i < ARRAY_SIZE(disabled); i++) {
			uint32_t summary = i == 1 ? XGMAC_DMA_NIS : XGMAC_DMA_AIS;

			*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = 0;
			*xgmac_register(test, XGMAC_DMA_STATUS) = disabled[i] | summary;
			require(!ops->irq_status_masked(priv, STMMAC_IRQ_ALL) &&
				*xgmac_register(test, XGMAC_DMA_STATUS) == (disabled[i] | summary),
				"disabled fatal, TX and RBU interrupts receive no acknowledgment");
		}
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) = XGMAC_DMA_IRQ_MASK;
		*xgmac_register(test, XGMAC_DMA_STATUS) =
			XGMAC_DMA_FBE | XGMAC_DMA_AIS | XGMAC_DMA_RI;
		require(ops->irq_status_masked(priv, STMMAC_IRQ_FATAL) == STMMAC_IRQ_FATAL &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == (XGMAC_DMA_FBE | XGMAC_DMA_AIS),
			"abnormal summary enables fatal bus errors independently of RX");
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_TPS | XGMAC_DMA_AIS;
		require(ops->irq_status_masked(priv, STMMAC_IRQ_FATAL) == STMMAC_IRQ_FATAL,
			"unexpected TX process stop is a fatal DMA event");
		const uint32_t errors[] = { XGMAC_DMA_RPS, XGMAC_DMA_DDE, XGMAC_DMA_CDE };

		for (unsigned int i = 0; i < ARRAY_SIZE(errors); i++) {
			*xgmac_register(test, XGMAC_DMA_STATUS) = errors[i] | XGMAC_DMA_AIS;
			require(ops->irq_status_masked(priv, STMMAC_IRQ_FATAL) ==
					STMMAC_IRQ_FATAL &&
				*xgmac_register(test, XGMAC_DMA_STATUS) ==
					(errors[i] | XGMAC_DMA_AIS),
				"RX stop and descriptor errors reach the fatal completion path");
		}
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_RI | XGMAC_DMA_NIS |
			XGMAC_DMA_FBE | XGMAC_DMA_AIS;
		require(ops->irq_status_masked(priv, STMMAC_IRQ_RX) == STMMAC_IRQ_RX &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == (XGMAC_DMA_RI | XGMAC_DMA_NIS),
			"normal RX acknowledgment leaves the unrelated abnormal summary alone");
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_EVENT),
			"unrelated MAC events do not consume packet completion status");
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_TI | XGMAC_DMA_NIS |
			XGMAC_DMA_FBE | XGMAC_DMA_AIS;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_EVENT) &&
			*xgmac_register(test, XGMAC_DMA_STATUS) ==
				(XGMAC_DMA_TI | XGMAC_DMA_NIS | XGMAC_DMA_FBE | XGMAC_DMA_AIS),
			"shared event leaves summaries of enabled foreign TX and fatal sources pending");
		require(XGMAC_DMA_IRQ_MASK == 0xc0c1,
			"default interrupt enables exclude idle TX buffer-unavailable events");
		*xgmac_register(test, XGMAC_DMA_STATUS) = XGMAC_DMA_TBU | XGMAC_DMA_NIS;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_EVENT) &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == XGMAC_DMA_NIS,
			"a masked idle TX condition only acknowledges its stale summary");
		*xgmac_register(test, XGMAC_DMA_INT_ENABLE) |= XGMAC_DMA_TBU;
		*xgmac_register(test, XGMAC_DMA_STATUS) =
			XGMAC_DMA_RBU | XGMAC_DMA_TBU | XGMAC_DMA_RI | XGMAC_DMA_TI |
			XGMAC_DMA_NIS | XGMAC_DMA_AIS;
		require(ops->irq_status_masked(priv, STMMAC_IRQ_EVENT) ==
				(STMMAC_IRQ_RX | STMMAC_IRQ_TX) &&
			*xgmac_register(test, XGMAC_DMA_STATUS) ==
				(XGMAC_DMA_RBU | XGMAC_DMA_TBU | XGMAC_DMA_AIS),
			"shared buffer events schedule queue work without consuming RI or TI");
		*xgmac_register(test, XGMAC_DMA_STATUS) =
			XGMAC_DMA_RI | XGMAC_DMA_NIS | XGMAC_DMA_AIS;
		require(!ops->irq_status_masked(priv, STMMAC_IRQ_EVENT) &&
			*xgmac_register(test, XGMAC_DMA_STATUS) ==
				XGMAC_DMA_AIS,
			"shared summary acknowledgement leaves the dedicated queue status alone");
		*xgmac_register(test, XGMAC_DMA_STATUS) = 0;
		priv->opened = true;
		priv->irqs[0].priv = priv;
		priv->irqs[2].priv = priv;
		require(stmmac_irq(0, &priv->irqs[2]) &&
			stmmac_irq(0, &priv->irqs[0]),
			"already-drained RX and split summaries keep their IRQs enabled");
	} else if (mode == 7) {
		const uint8_t mac[] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
		const int speeds[] = { 10, 100, 1000, 2500, 5000, 10000 };
		const unsigned int encodings[] = { 7, 4, 3, 2, 5, 0 };

		ops->set_mac(priv, mac);
		require(*xgmac_register(test, XGMAC_ADDR_LOW) == 0x33221102 &&
			*xgmac_register(test, XGMAC_ADDR_HIGH) == 0x80005544,
			"MAC address uses XGMAC offsets and address enable");
		ops->set_filter(priv, NETDEV_F_PROMISC | NETDEV_F_ALLMULTI);
		require(*xgmac_register(test, XGMAC_PACKET_FILTER) == 0x491,
			"promiscuous and all-multicast filter modes compose");
		ops->set_filter(priv, 0);
		require(*xgmac_register(test, XGMAC_PACKET_FILTER) == 0x480,
			"normal filtering retains perfect address matches after promiscuous mode");
		for (unsigned int i = 0; i < ARRAY_SIZE(speeds); i++) {
			*xgmac_register(test, XGMAC_TX_CONFIG) = XGMAC_TX_JD | XGMAC_TX_ENABLE;
			require(!ops->set_link_checked(priv, speeds[i], DUPLEX_FULL) &&
				!priv->io_error && *xgmac_register(test, XGMAC_TX_CONFIG) ==
				((encodings[i] << 29) | XGMAC_TX_JD | XGMAC_TX_ENABLE),
				"speed selection preserves MAC enable and jabber configuration");
		}
		test->phy.interface = PHY_INTERFACE_MODE_USXGMII;
		require(!ops->set_link_checked(priv, SPEED_2500, DUPLEX_FULL) &&
			(*xgmac_register(test, XGMAC_TX_CONFIG) >> 29) == 6,
			"2500 Mbps distinguishes GMII and XGMII encodings");
		require(ops->set_link_checked(priv, SPEED_1000, DUPLEX_HALF) == ENOTSUP &&
			!priv->io_error,
			"unsupported duplex cannot advertise working carrier");
		*xgmac_register(test, XGMAC_VERSION) = 0x21;
		require(ops->set_link_checked(priv, SPEED_100, DUPLEX_FULL) == ENOTSUP &&
			!priv->io_error,
			"older XGMAC cannot silently select unsupported low speed");
		require(!ops->set_link_checked(priv, SPEED_1000, DUPLEX_FULL) &&
			!priv->io_error,
			"supported negotiation recovers without clearing genuine MMIO faults");
	} else if (mode == 8) {
		require(ops->mdio_read(priv, -1, 0) == -EINVAL &&
			ops->mdio_read(priv, 32, 0) == -EINVAL &&
			ops->mdio_read(priv, 0, -1) == -EINVAL &&
			ops->mdio_read(priv, 0, 32) == -EINVAL &&
			ops->mdio_read_c45(priv, 0, -1, 0) == -EINVAL &&
			ops->mdio_read_c45(priv, 0, 32, 0) == -EINVAL,
			"invalid MDIO fields never truncate to another PHY or register");
		test->platform.csr_clock_rate = 0;
		require(ops->mdio_write(priv, 0, 0, 0) == -EINVAL &&
			!*xgmac_register(test, XGMAC_MDIO_DATA),
			"unknown MDIO input clock fails without issuing a command");
		test->platform.csr_clock_rate = 506000000;
		require(ops->mdio_read(priv, 0, 0) == -EINVAL,
			"unsupported CSR rate cannot exceed the MDC clock limit");
		test->platform.csr_clock_rate = 125000000;
		*xgmac_register(test, XGMAC_VERSION) = 0x21;
		require(ops->mdio_read(priv, 4, 0) == -ENODEV,
			"pre-2.20 Clause22 PHY addresses above three are rejected");
		*xgmac_register(test, XGMAC_VERSION) = 0x31;
		*xgmac_register(test, XGMAC_MDIO_DATA) = XGMAC_MDIO_BUSY;
		*xgmac_register(test, XGMAC_MDIO_ADDR) = 0xdeadbeef;
		require(ops->mdio_read(priv, 1, 2) == -ETIMEDOUT &&
			*xgmac_register(test, XGMAC_MDIO_ADDR) == 0xdeadbeef,
			"busy MDIO preserves the in-flight transaction");
		*xgmac_register(test, XGMAC_MDIO_DATA) = 0;
		require(ops->mdio_write(priv, 31, 31, 0xabcd) == -ETIMEDOUT &&
			*xgmac_register(test, XGMAC_MDIO_ADDR) == 0x001f001f &&
			*xgmac_register(test, XGMAC_MDIO_C22P) == BIT(31) &&
			*xgmac_register(test, XGMAC_MDIO_DATA) == 0x0045abcd,
			"Clause22 command encoding is retained when RAM provides no completion");
		*xgmac_register(test, XGMAC_MDIO_DATA) = 0;
		require(ops->mdio_write_c45(priv, 31, 7, 0x1234, 0x5678) == -ETIMEDOUT &&
			*xgmac_register(test, XGMAC_MDIO_ADDR) == 0x00ff1234 &&
			!*xgmac_register(test, XGMAC_MDIO_C22P) &&
			*xgmac_register(test, XGMAC_MDIO_DATA) == 0x00415678,
			"Clause45 uses devad and full register address without Clause22 SADDR");
	} else if (mode == 9) {
		priv->mmio_size = XGMAC_DMA_STATUS;
		*xgmac_register(test, XGMAC_DMA_STATUS) = 0xa5a5a5a5;
		require(ops->init(priv) == EFAULT &&
			*xgmac_register(test, XGMAC_DMA_STATUS) == 0xa5a5a5a5,
			"last register bounds reject an undersized hardware window");
		priv->io_error = 0;
		priv->mmio_size = XGMAC_DMA_MODE;
		require(ops->reset(priv) == EFAULT,
			"reset polling reports MMIO bounds failure rather than completion");
	} else if (mode == 10) {
		test->config.rx_watchdog = 0xa0;
		test->config.rx_coal_frames = 32;
		require(!ops->init(priv) && !ops->start_checked(priv) &&
			*xgmac_register(test, XGMAC_DMA_RX_WATCHDOG) == 0xa0,
			"watchdog bounds latency for frames without IOC");
		for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++) {
			stmmac_desc desc;
			bool interrupt = stmmac_coalesce_interrupt(i, 32);

			priv->descs->init_rx(&desc, priv->rx_buf[i].hw, false, interrupt);
			require(priv->descs->owned(&desc) &&
				!!(le32toh(desc.des3) & BIT(30)) == (i % 32 == 31),
				"only each frame threshold requests an immediate interrupt");
		}
		ops->rx_irq_enable(priv, false);
		require(*xgmac_register(test, XGMAC_DMA_INT_ENABLE) ==
			(XGMAC_DMA_IRQ_MASK & ~(XGMAC_DMA_RI | XGMAC_DMA_RBU)),
			"RX polling preserves TX and fatal interrupt enables");
		ops->rx_irq_enable(priv, true);
		require(*xgmac_register(test, XGMAC_DMA_INT_ENABLE) == XGMAC_DMA_IRQ_MASK,
			"RX completion rearm restores both receive sources");
	} else if (mode == 11) {
		stmmac_hw_ops hw = *ops;
		stmmac_desc *ring = zalloc(STMMAC_RX_RING_SIZE * sizeof(*ring));

		require(ring, "poll fixture allocates a complete receive ring");
		priv->rx_desc = ring;
		priv->rx_desc_dma = UINT64_MAX;
		priv->glue = test;
		hw.kick_rx = xgmac_poll_tail;
		hw.rx_irq_enable = xgmac_poll_irq;
		priv->hw = &hw;
		priv->opened = true;
		priv->rx_cur = STMMAC_RX_RING_SIZE - 8;
		for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++) {
			priv->descs->init_rx(&ring[i], 0, false, true);
			priv->rx_buf[i].dma = UINT64_MAX;
		}
		for (unsigned int i = 0; i < STMMAC_RX_POLL_BUDGET + 3; i++)
			ring[(priv->rx_cur + i) % STMMAC_RX_RING_SIZE].des3 = htole32(BIT(30));
		bool bounded = stmmac_rx_poll(priv) == STMMAC_RX_POLL_BUDGET &&
			priv->rx_cur == STMMAC_RX_POLL_BUDGET - 8 &&
			priv->rx_pending && priv->rx_irq_masked && !priv->rx_active &&
			test->kicks == 1 && test->tail == priv->rx_desc_hw +
			priv->rx_cur * sizeof(*ring);
		bool drained = stmmac_rx_poll(priv) == 3 && !priv->rx_pending &&
			!priv->rx_irq_masked && test->kicks == 2;
		test->inject = true;
		bool raced = !stmmac_rx_poll(priv) && priv->rx_pending && priv->rx_irq_masked;
		bool recovered = stmmac_rx_poll(priv) == 1 && !priv->rx_pending &&
			!priv->rx_irq_masked && test->kicks == 3;
		priv->opened = false;
		bool stopped = !stmmac_rx_poll(priv) && test->kicks == 3;
		free(ring);
		require(bounded && drained, "bounded polling wraps and publishes one refill tail per batch");
		require(raced && recovered, "completion during rearm schedules another poll without a lost wake");
		require(stopped, "closed receive admission cannot publish another tail");
	} else if (mode == 12) {
		test->config.axi_read_requests = 32;
		test->config.axi_write_requests = 32;
		test->config.axi_burst_mask = XGMAC_DMA_BLEN_MASK;
		require(!ops->init(priv) &&
			*xgmac_register(test, XGMAC_DMA_SYSBUS) == 0x1f1f18fe,
			"AXI enables 4 through 256 beat bursts and 32 outstanding requests");
		test->config.axi_read_requests = 64;
		test->config.axi_write_requests = 1;
		require(!ops->init(priv) &&
			*xgmac_register(test, XGMAC_DMA_SYSBUS) == 0x003f18fe,
			"AXI outstanding limits use independent six-bit fields");
	}
	require(test->words[0] == 0xbadcafe1 &&
		test->words[ARRAY_SIZE(test->words) - 1] == 0xbadcafe2,
		"backend MMIO accesses leave both window guards intact");
	r = 0;
out:
	*checks = test->checks;
	free(test);
	return r;
}

static int stmmac_xgmac_selftest(void)
{
	unsigned int total = 0;

	for (unsigned int mode = 0; mode < 13; mode++) {
		unsigned int checks = 0;
		int r = xgmac_run(mode, &checks);

		total += checks;
		log_info("XGMAC backend RAM mode %u: %u checks, result %d",
			 mode, checks, r);
		if (r)
			return r;
	}
	log_info("XGMAC backend RAM self test done: 13 modes, %u checks, 0 failures",
		 total);
	return 0;
}

REGISTER_DRIVER_SELFTEST(stmmac_xgmac, "stmmac-xgmac",
			 "XGMAC backend registers and checked DMA stop passed",
			 stmmac_xgmac_selftest, SELFTEST_DEFAULT);
