// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "stmmac-descriptor-test"
#include<kernel/tests/selftest.h>
#include "stmmac-resource-selftest.h"

static struct stmmac_test *descriptor_active;

static void descriptor_rx_status(const stmmac_desc *desc,
				 struct stmmac_rx_status *status)
{
	struct stmmac_test *test = descriptor_active;
	stmmac_priv *priv = test->mac_dev->data;
	const uint32_t *word = test->mode == 14 ? &desc->des0 : &desc->des3;

	test->decoded_index = desc - priv->rx_desc;
	test->decoded_before = le32toh(__atomic_load_n(word, __ATOMIC_RELAXED));
	test->base_descs->rx_status(desc, status);
	test->decoded_after = le32toh(__atomic_load_n(word, __ATOMIC_RELAXED));
	test->decoded = *status;
}

static void descriptor_rx_tail(stmmac_priv *priv, dma_addr_t tail)
{
	net_packet_handler *handler = priv->glue;
	struct stmmac_test *test = handler->private;

	test->rx_tail = tail;
	test->rx_kicks++;
}

void stmmac_test_descriptor_configure(struct stmmac_test *test)
{
	if (test->mode == 14 || test->mode == 18) {
		test->hw.descs = &stmmac_legacy_desc_ops;
		if (test->mode == 14)
			test->offset = 0;
	} else if (test->mode == 15) {
		test->hw.descs = &stmmac_v4_desc_ops;
	} else if (test->mode >= 16) {
		test->hw.descs = &stmmac_xgmac_desc_ops;
		if (test->mode == 19)
			test->hw.dma_64bit = false;
	}
	if ((test->mode >= 14 && test->mode <= 16) || test->mode == 21) {
		test->hw.kick_rx = descriptor_rx_tail;
		test->base_descs = test->hw.descs;
		test->trace_descs = *test->base_descs;
		test->trace_descs.rx_status = descriptor_rx_status;
		test->hw.descs = &test->trace_descs;
		descriptor_active = test;
	}
}

int stmmac_test_descriptor_invalid(struct stmmac_test *test,
				   struct stmmac_resources *resources)
{
	stmmac_priv *priv = test->mac_dev->data;
	int r = EIO;

	for (unsigned int i = 0; i < 6; i++) {
		test->invalid_descs = stmmac_xgmac_desc_ops;
		test->hw.mdio_read_c45 =
			i == 4 ? stmmac_dwxgmac2_ops.mdio_read_c45 : NULL;
		test->hw.mdio_write_c45 =
			i == 5 ? stmmac_dwxgmac2_ops.mdio_write_c45 : NULL;
		if (i == 0)
			test->invalid_descs.owned = NULL;
		if (i == 1)
			test->invalid_descs.address_bits = 33;
		if (i == 2)
			test->invalid_descs.rx_buffer_size = ETH_FRAME_LEN;
		if (i == 3)
			test->invalid_descs.rx_buffer_size =
				STMMAC_BUFFER_SIZE + 1;
		test->hw.descs = &test->invalid_descs;
		mac_require(
			stmmac_probe_resources(test->mac_dev, &test->platform,
					       resources) == EINVAL &&
				!priv->initialized && !test->resets &&
				!test->maps,
			"invalid descriptor or MDIO operations fail before hardware or DMA side effects");
	}
	r = 0;
out:
	return r;
}

static int descriptor_receive(net_device *dev, uint16_t protocol,
			      const void *packet, size_t length,
			      const net_packet_info *info, void *context)
{
	struct stmmac_test *test = context;
	stmmac_priv *priv = test->mac_dev->data;

	if (dev != priv->netdev)
		return ENOPROTOOPT;
	if (protocol != 0x88b5 || length != test->expected_length - ETH_HLEN ||
	    !info || info->link_header_length != ETH_HLEN ||
	    memcmp(packet, test->expected_rx + ETH_HLEN, length))
		__atomic_store_n(&test->rx_bad, 1, __ATOMIC_RELEASE);
	__atomic_add_fetch(&test->received, 1, __ATOMIC_RELEASE);
	return 0;
}

static bool descriptor_rx(struct stmmac_test *test, unsigned int raw_length,
			  bool last, bool first, bool error, bool context,
			  bool delivered)
{
	stmmac_priv *priv = test->mac_dev->data;
	bool legacy = test->mode == 14;
	uintn_t flags = spinlock_lock_irqsave(&priv->state_lock);
	unsigned int index = priv->rx_cur;
	unsigned int received =
		__atomic_load_n(&test->received, __ATOMIC_ACQUIRE);
	unsigned int kicks = test->rx_kicks;
	uintn_t stats = spinlock_lock_irqsave(&priv->netdev->lock);
	uint64_t packets = priv->netdev->stats.rx_packets;
	uint64_t errors = priv->netdev->stats.rx_errors;
	uint64_t drops = priv->netdev->stats.rx_dropped;
	stmmac_desc *desc = &priv->rx_desc[index];
	uint32_t value =
		legacy ? (raw_length << 16) | (last ? BIT(8) : 0) |
				 (first ? BIT(9) : 0) :
			 raw_length | (last ? BIT(28) : 0) |
				 (test->mode == 15 && first ? BIT(29) : 0);
	bool rearmed = false, address_ok = false;
	bool counters_ok;

	spinlock_unlock_irqrestore(&priv->netdev->lock, stats);

	if (!priv->descs->owned(desc)) {
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		return false;
	}
	if (error)
		value |= BIT(15);
	if (context)
		value |= BIT(30);
	test->published = value;
	test->published_index = index;
	test->producer_active = priv->rx_active;
	test->expected_length = raw_length == 1518 ? 1514 : 60;
	for (unsigned int i = 0; i < sizeof(test->expected_rx); i++)
		test->expected_rx[i] = i ^ 0x6d;
	memcpy(test->expected_rx, priv->netdev->dev_addr, ETH_ALEN);
	memcpy(test->expected_rx + ETH_ALEN, "\x02\xaa\xbb\xcc\xdd\xee",
	       ETH_ALEN);
	test->expected_rx[12] = 0x88;
	test->expected_rx[13] = 0xb5;
	uint32_t sequence = htobe32(kicks + 1);

	memcpy(test->expected_rx + ETH_HLEN, &sequence, sizeof(sequence));
	memcpy(priv->rx_buf[index].cpu, test->expected_rx,
	       test->expected_length + ETH_FCS_LEN);
	if (!legacy) {
		desc->des0 = htole32(0xdeadbeef);
		desc->des1 = htole32(0xa5a5a5a5);
		desc->des2 = htole32(0x12345678);
	}
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(legacy ? &desc->des0 : &desc->des3, htole32(value),
			 __ATOMIC_RELEASE);
	/* Publish simulated device writes before the driver's CPU invalidation. */
	if (!priv->rx_buf[index].cpu_coherent)
		dma_sync_single_for_device(priv->dma_dev, priv->rx_buf[index].dma,
					   STMMAC_BUFFER_SIZE, DMA_TO_DEVICE);
	if (!priv->rx_desc_coherent)
		dma_sync_single_for_device(priv->dma_dev, priv->rx_desc_dma,
					   STMMAC_RX_RING_SIZE * sizeof(*desc), DMA_TO_DEVICE);
	test->readback = le32toh(__atomic_load_n(
		legacy ? &desc->des0 : &desc->des3, __ATOMIC_RELAXED));
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	test->pending = STMMAC_IRQ_RX;
	if (!irq_dispatch_domain(test->interrupts, 0, 0))
		return false;
	selftest_wait_loop_state("STMMAC RX descriptor is rearmed","index=%u rearmed=0",index) {
		flags = spinlock_lock_irqsave(&priv->state_lock);
		rearmed = priv->descs->owned(desc) &&
			  priv->rx_cur == (index + 1) % STMMAC_RX_RING_SIZE &&
			  !priv->rx_active;
		if (rearmed) {
			dma_addr_t address = priv->rx_buf[index].hw;
			uint32_t own = legacy ? BIT(31) :
						BIT(31) | BIT(30) |
							(test->mode == 15 ?
								 BIT(24) :
								 0);

			address_ok =
				legacy ?
					le32toh(desc->des2) == address &&
						le32toh(desc->des0) == own &&
						le32toh(desc->des1) ==
							(2047U |
							 (index == STMMAC_RX_RING_SIZE -
										  1 ?
								  BIT(25) :
								  0)) :
					le32toh(desc->des0) ==
							(uint32_t)address &&
						le32toh(desc->des1) ==
							(uint32_t)(address >>
								   32) &&
						!desc->des2 &&
						le32toh(desc->des3) == own;
			address_ok =
				address_ok && test->rx_kicks == kicks + 1 &&
				test->rx_tail == priv->rx_desc_hw +
							 index * sizeof(*desc);
		}
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		if (rearmed)
			break;
		task_msleep(1);
	}
	stats = spinlock_lock_irqsave(&priv->netdev->lock);
	counters_ok = priv->netdev->stats.rx_packets == packets + delivered &&
		      priv->netdev->stats.rx_errors ==
			      errors + (!delivered && !context) &&
		      priv->netdev->stats.rx_dropped ==
			      drops + (!delivered && !context);
	spinlock_unlock_irqrestore(&priv->netdev->lock, stats);
	flags = spinlock_lock_irqsave(&priv->state_lock);
	uint32_t before = test->decoded_before, after = test->decoded_after;
	struct stmmac_rx_status decoded = test->decoded;
	unsigned int cur = priv->rx_cur;
	bool coherent_status =
		test->published == test->readback && !test->producer_active &&
		test->decoded_index == index && before == test->published &&
		after == test->published;
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	bool success = rearmed && address_ok && counters_ok &&
		       coherent_status &&
		       !__atomic_load_n(&test->rx_bad, __ATOMIC_ACQUIRE) &&
		       __atomic_load_n(&test->received, __ATOMIC_ACQUIRE) ==
			       received + delivered;
	if (!success) {
		log_error(
			"RX trace mode%u index%u cur%u active%u rearmed%u addr%u stats%u status%u",
			test->mode, index, cur, test->producer_active, rearmed,
			address_ok, counters_ok, coherent_status);
		log_error(
			"RX WB sent %#x read %#x decoded %#x/%#x length %u flags %#x received %u/%u bad%u",
			test->published, test->readback, before, after,
			(unsigned int)decoded.length, decoded.flags,
			__atomic_load_n(&test->received, __ATOMIC_ACQUIRE),
			received + delivered,
			__atomic_load_n(&test->rx_bad, __ATOMIC_ACQUIRE));
	}
	return success;
}

static bool descriptor_tx(struct stmmac_test *test)
{
	stmmac_priv *priv = test->mac_dev->data;
	uint8_t packet[60] = { 0 };
	bool legacy = test->mode == 14;
	uintn_t flags;
	unsigned int head;
	uint64_t errors, generation;

	for (unsigned int pass = 0; pass < 2; pass++) {
		int r = 0;

		for (unsigned int i = 0; i <= STMMAC_TX_RING_SIZE && !r; i++)
			r = priv->netdev->ops->start_xmit(priv->netdev, packet,
							  sizeof(packet));
		if (r != ENOSPC)
			return false;
		flags = spinlock_lock_irqsave(&priv->state_lock);
		bool valid = priv->tx_used == STMMAC_TX_RING_SIZE;

		head = priv->tx_head;
		for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++) {
			stmmac_desc *desc = &priv->tx_desc[i];
			dma_addr_t address = priv->tx_buf[i].hw;
			uint32_t control =
				le32toh(legacy ? desc->des1 : desc->des3);

			valid = valid && priv->descs->owned(desc) &&
				(control & (legacy ? BIT(29) | BIT(30) :
						     BIT(29) | BIT(28))) ==
					(legacy ? BIT(29) | BIT(30) :
						  BIT(29) | BIT(28));
			valid = valid &&
				(legacy ? le32toh(desc->des2) == address :
					  le32toh(desc->des0) ==
							  (uint32_t)address &&
						  le32toh(desc->des1) ==
							  (uint32_t)(address >>
								     32));
			if (legacy)
				valid = valid &&
					!!(control & BIT(25)) ==
						(i == STMMAC_TX_RING_SIZE - 1);
			valid = valid &&
				!!((legacy ? control : le32toh(desc->des2)) & BIT(31)) ==
					stmmac_coalesce_interrupt(i, 16);
			if (!legacy)
				valid = valid && (le32toh(desc->des2) & 0x3fffU) ==
					(control & 0x7fffU);
			uint32_t *owner = legacy ? &desc->des0 : &desc->des3;
			uint32_t value = le32toh(*owner) & ~BIT(31);

			if (i == priv->tx_tail)
				value |= BIT(15);
			__atomic_store_n(owner, htole32(value),
					 __ATOMIC_RELEASE);
		}
		uintn_t stats = spinlock_lock_irqsave(&priv->netdev->lock);

		errors = priv->netdev->stats.tx_errors;
		generation = priv->netdev->tx_wake_generation;
		spinlock_unlock_irqrestore(&priv->netdev->lock, stats);
		if (!priv->tx_desc_coherent)
			dma_sync_single_for_device(priv->dma_dev, priv->tx_desc_dma,
						   STMMAC_TX_RING_SIZE * sizeof(stmmac_desc),
						   DMA_TO_DEVICE);
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		if (!valid)
			return false;
		test->pending = STMMAC_IRQ_TX;
		if (!irq_dispatch_domain(test->interrupts, 1, 0))
			return false;
		flags = spinlock_lock_irqsave(&priv->state_lock);
		stats = spinlock_lock_irqsave(&priv->netdev->lock);
		valid = priv->tx_tail == head &&
			!priv->netdev->tx_stopped &&
			priv->netdev->tx_wake_generation == generation + 1 &&
			priv->netdev->stats.tx_errors ==
				errors + (test->base_descs != &stmmac_xgmac_desc_ops);
		spinlock_unlock_irqrestore(&priv->netdev->lock, stats);
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		if (!valid)
			return false;
	}
	if (priv->netdev->ops->start_xmit(priv->netdev, packet, sizeof(packet)))
		return false;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	stmmac_desc *desc = &priv->tx_desc[priv->tx_tail];
	uint32_t *owner = legacy ? &desc->des0 : &desc->des3;
	uintn_t stats = spinlock_lock_irqsave(&priv->netdev->lock);

	generation = priv->netdev->tx_wake_generation;
	spinlock_unlock_irqrestore(&priv->netdev->lock, stats);

	__atomic_store_n(owner, htole32(le32toh(*owner) & ~BIT(31)),
			 __ATOMIC_RELEASE);
	if (!priv->tx_desc_coherent)
		dma_sync_single_for_device(priv->dma_dev, priv->tx_desc_dma,
					   STMMAC_TX_RING_SIZE * sizeof(stmmac_desc),
					   DMA_TO_DEVICE);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (priv->netdev->ops->start_xmit(priv->netdev, packet, sizeof(packet)))
		return false;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	stats = spinlock_lock_irqsave(&priv->netdev->lock);
	bool batched = priv->tx_used == 2 &&
		priv->netdev->tx_wake_generation == generation;

	spinlock_unlock_irqrestore(&priv->netdev->lock, stats);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (!batched)
		return false;
	for (unsigned int i = 2; i < 16; i++)
		if (priv->netdev->ops->start_xmit(priv->netdev, packet, sizeof(packet)))
			return false;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	for (unsigned int i = 0; i < 16; i++) {
		desc = &priv->tx_desc[(priv->tx_tail + i) % STMMAC_TX_RING_SIZE];
		owner = legacy ? &desc->des0 : &desc->des3;
		__atomic_store_n(owner, htole32(le32toh(*owner) & ~BIT(31)),
				 __ATOMIC_RELEASE);
	}
	if (!priv->tx_desc_coherent)
		dma_sync_single_for_device(priv->dma_dev, priv->tx_desc_dma,
					   STMMAC_TX_RING_SIZE * sizeof(stmmac_desc),
					   DMA_TO_DEVICE);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (priv->netdev->ops->start_xmit(priv->netdev, packet, sizeof(packet)))
		return false;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	stats = spinlock_lock_irqsave(&priv->netdev->lock);
	bool reclaimed = priv->tx_used == 1 &&
		priv->netdev->tx_wake_generation == generation;

	spinlock_unlock_irqrestore(&priv->netdev->lock, stats);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	return reclaimed;
}

static int descriptor_packets(struct stmmac_test *test)
{
	stmmac_priv *priv = test->mac_dev->data;
	const struct stmmac_desc_ops *expected =
		test->mode == 14 ? &stmmac_legacy_desc_ops :
		test->mode == 15 ? &stmmac_v4_desc_ops :
				   &stmmac_xgmac_desc_ops;
	int r = EIO;

	test->handler = (net_packet_handler){
		.protocol = 0x88b5,
		.receive = descriptor_receive,
		.private = test,
	};
	priv->glue = &test->handler;
	mac_require(
		priv->descs == &test->trace_descs &&
			test->base_descs == expected &&
			!net_packet_handler_register(&test->handler),
		"explicit descriptor format drives a native packet consumer");
	mac_require(
		descriptor_tx(test),
		"two full TX rings wrap and reclaim with format-specific completion status");
	uintn_t flags = spinlock_lock_irqsave(&priv->netdev->lock);
	uint32_t saved_mtu = priv->netdev->mtu;

	priv->netdev->mtu = 9000;
	spinlock_unlock_irqrestore(&priv->netdev->lock, flags);
	bool bounded =
		descriptor_rx(test, 4096, true, true, false, false, false) &&
		priv->netdev->ops->start_xmit(priv->netdev, test->expected_rx,
					      test->mode == 14 ? 2048 : 2049) ==
			EINVAL;

	flags = spinlock_lock_irqsave(&priv->netdev->lock);
	priv->netdev->mtu = saved_mtu;
	spinlock_unlock_irqrestore(&priv->netdev->lock, flags);
	mac_require(
		bounded,
		"allocation and descriptor capacities bound RX and TX independently of MTU");
	for (unsigned int i = 0; i < 4 * STMMAC_RX_RING_SIZE + 1; i++)
		mac_require(
			descriptor_rx(test, 64, true, true, false, false, true),
			"native RX worker receives bytes and rearms encoded descriptors across wrap");
	mac_require(descriptor_rx(test, 1518, true, true, false, false, true),
		    "maximum standard Ethernet frame excludes exactly one FCS");
	mac_require(
		descriptor_rx(test, 17, true, true, false, false, false) &&
			descriptor_rx(test, 3, true, true, false, false,
				      false) &&
			descriptor_rx(test, 1520, true, true, false, false,
				      false) &&
			descriptor_rx(test, 2049, true, true, false, false,
				      false),
		"short, FCS-underflow, MTU and allocation overrun lengths never enter the stack");
	mac_require(
		descriptor_rx(test, 64, true, true, true, false, false),
		"descriptor error summary drops the frame before protocol delivery");
	mac_require(
		descriptor_rx(test, 64, false, true, false, false, false) &&
			descriptor_rx(test, 64, true, false, false, false,
				      false) &&
			descriptor_rx(test, 64, true, true, false, false, true),
		"unsupported fragments drain through LAST and the next complete frame recovers");
	if (test->mode != 14)
		mac_require(
			descriptor_rx(test, 64, true, true, false, true,
				      false) &&
				descriptor_rx(test, 64, false, true, false,
					      false, false) &&
				descriptor_rx(test, 64, true, true, false, true,
					      false) &&
				descriptor_rx(test, 64, true, false, false,
					      false, false) &&
				descriptor_rx(test, 64, true, true, false,
					      false, true),
			"RX context cannot become packet data or finish a fragmented frame");
	if (test->mode == 15)
		mac_require(
			descriptor_rx(test, 64, true, false, false, false,
				      false) &&
				descriptor_rx(test, BIT(14) | 64, true, true,
					      false, false, false),
			"DWMAC4 FIRST and full fifteen-bit length must satisfy the frame bounds");
	if (test->base_descs == &stmmac_xgmac_desc_ops)
		mac_require(
			descriptor_rx(test, BIT(14) | 64, true, true, false,
				      false, true) &&
				descriptor_rx(test, BIT(29) | 64, true, true, false,
					      false, true) &&
				!(test->decoded.flags & STMMAC_RX_CONTEXT),
			"XGMAC length uses fourteen bits and bit 29 is not RX context");
	r = 0;
out:
	return r;
}

int stmmac_test_descriptors(struct stmmac_test *test)
{
	stmmac_priv *priv = test->mac_dev->data;
	net_device *dev = priv->netdev;
	uintn_t tx_flags, dev_flags;
	bool blocked;
	int r;

	/* Autoconfiguration can otherwise block RX or send into the RAM ring. */
	r = mutex_lock_uninterruptible(&dev->lifecycle_lock);
	if (r)
		return r;
	tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags = spinlock_lock_irqsave(&dev->lock);
	blocked = dev->tx_blocked;
	dev->tx_blocked = true;
	spinlock_unlock_irqrestore(&dev->lock, dev_flags);
	while (dev->tx_active) {
		r = wait_queue_wait_guarded_irqsave(
			&dev->tx_wait, &dev->tx_lock, &tx_flags);
		if (r)
			break;
	}
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	if (!r)
		r = descriptor_packets(test);
	tx_flags = spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags = spinlock_lock_irqsave(&dev->lock);
	dev->tx_blocked = blocked;
	spinlock_unlock_irqrestore(&dev->lock, dev_flags);
	spinlock_unlock_irqrestore(&dev->tx_lock, tx_flags);
	mutex_unlock(&dev->lifecycle_lock);
	return r;
}
