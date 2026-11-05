// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "stmmac-resource-test"
#include "stmmac-resource-selftest.h"

struct stmmac_test_data {
	struct stmmac_test *test;
};
static struct stmmac_test *stmmac_tests;
static unsigned int stmmac_serial;

bool stmmac_test_check(struct stmmac_test *test, bool success,
		       const char *message)
{
	test->checks++;
	if (!success) {
		test->failures++;
		log_error("FAIL: mode%u %s", test->mode, message);
	}
	return success;
}

static struct stmmac_test *stmmac_test_for(stmmac_priv *priv)
{
	struct stmmac_test_data *data = priv->dev->parent->data;

	return data->test;
}

static iommu_domain *stmmac_test_domain(iommu_provider *provider,
					device *consumer,
					const iommu_fwspec *specs,
					unsigned int count)
{
	struct stmmac_test *test = provider->private;

	(void)specs;
	(void)count;
	if (consumer != test->dma_dev ||
	    test->provider_dev->status != DEVICE_STARTED)
		return NULL;
	test->domains++;
	test->domain.private = test;
	test->domain.aperture_end = test->mode == 14 ? UINT32_MAX : TEST_MASK;
	return &test->domain;
}

static void stmmac_test_domain_free(iommu_domain *domain)
{
	struct stmmac_test *test = domain->private;

	stmmac_test_check(
		test, !test->attached && test->maps == test->unmaps,
		"domain retirement follows complete native mapping release");
	test->frees++;
}

static int stmmac_test_attach(iommu_domain *domain, device *dev,
			      const iommu_fwspec *specs, unsigned int count)
{
	struct stmmac_test *test = domain->private;

	if (dev != test->dma_dev || count != 1 || specs[0].args_count != 1 ||
	    specs[0].args[0] != 0x620)
		return EINVAL;
	test->attached = true;
	return 0;
}

static int stmmac_test_detach(iommu_domain *domain, device *dev)
{
	struct stmmac_test *test = domain->private;

	if (dev != test->dma_dev || test->maps != test->unmaps)
		return EBUSY;
	test->attached = false;
	return 0;
}

static int stmmac_test_map(iommu_domain *domain, uint64_t iova, uint64_t phys,
			   size_t size, unsigned int prot)
{
	struct stmmac_test *test = domain->private;
	size_t pages = size / PAGE_SIZE, available = 0;

	(void)prot;
	if (!test->attached || !size || size % PAGE_SIZE)
		return EINVAL;
	for (unsigned int slot = 0; slot < TEST_PAGES; slot++)
		if (!test->iova[slot])
			available++;
	if (pages > available)
		return ENOSPC;
	for (unsigned int slot = 0; pages && slot < TEST_PAGES; slot++) {
		if (test->iova[slot])
			continue;
		test->iova[slot] = iova;
		test->phys[slot] = phys;
		test->maps++;
		iova += PAGE_SIZE;
		phys += PAGE_SIZE;
		pages--;
	}
	return 0;
}

static size_t stmmac_test_unmap(iommu_domain *domain, uint64_t iova,
				size_t size)
{
	struct stmmac_test *test = domain->private;

	if (!size || size % PAGE_SIZE)
		return 0;
	test->attempts += size / PAGE_SIZE;
	if (test->fail_unmap && test->attempts >= test->fail_unmap)
		return 0;
	size_t unmapped = 0;

	for (unsigned int i = 0; i < TEST_PAGES; i++) {
		if (test->iova[i] >= iova && test->iova[i] - iova < size) {
			test->iova[i] = test->phys[i] = 0;
			test->unmaps++;
			unmapped += PAGE_SIZE;
		}
	}
	return unmapped;
}

static uint64_t stmmac_test_translate(iommu_domain *domain, uint64_t iova)
{
	struct stmmac_test *test = domain->private;

	for (unsigned int i = 0; i < TEST_PAGES; i++)
		if (test->iova[i] && iova >= test->iova[i] &&
		    iova - test->iova[i] < PAGE_SIZE)
			return test->phys[i] + iova - test->iova[i];
	return UINT64_MAX;
}

static const iommu_ops stmmac_test_iommu = {
	.domain_alloc = stmmac_test_domain,
	.domain_free = stmmac_test_domain_free,
	.attach_dev = stmmac_test_attach,
	.detach_dev = stmmac_test_detach,
	.map = stmmac_test_map,
	.unmap = stmmac_test_unmap,
	.iova_to_phys = stmmac_test_translate,
};

static int stmmac_test_irq_control(irq_data *data, bool enabled)
{
	struct stmmac_test *test = data->chip_data;

	if (enabled && test->irq_enable_error)
		return test->irq_enable_error;
	if (enabled)
		test->enabled |= BIT(data->hwirq);
	else
		test->enabled &= ~BIT(data->hwirq);
	return 0;
}

static int stmmac_test_provider_probe(device *dev)
{
	struct stmmac_test *test = ((struct stmmac_test_data *)dev->data)->test;
	int r;

	test->provider = (iommu_provider){
		.dev = dev,
		.ops = &stmmac_test_iommu,
		.private = test,
		.iommu_cells = 1,
	};
	r = iommu_provider_register(&test->provider);
	if (r)
		return r;
	test->registered = true;
	test->chip = (irq_chip){
		.name = "stmmac-ram-sources",
		.set_enabled_checked =
			test->mode == 13 ? NULL : stmmac_test_irq_control,
	};
	test->interrupts = irq_domain_create("stmmac-ram-sources", test->tree,
					     dev->of.node, 3, &test->chip, NULL,
					     test, NULL, 0);
	if (!test->interrupts)
		return errno ? errno : ENOMEM;
	for (unsigned int i = 0; i < 3; i++) {
		r = irq_domain_create_mapping(test->interrupts, i,
					      IRQ_TYPE_LEVEL_HIGH,
					      &test->irq[i]);
		if (r)
			return r;
	}
	return 0;
}

static int stmmac_test_provider_remove(device *dev)
{
	struct stmmac_test *test = ((struct stmmac_test_data *)dev->data)->test;
	int r;

	if (test->interrupts) {
		r = irq_domain_dispose_mappings(test->interrupts);
		if (!r)
			r = irq_domain_remove(test->interrupts);
		if (r)
			return r;
		test->interrupts = NULL;
	}
	if (test->registered) {
		r = iommu_provider_unregister(&test->provider);
		if (r)
			return r;
		test->registered = false;
	}
	return 0;
}

static int stmmac_test_dma_probe(device *dev)
{
	struct stmmac_test *test = ((struct stmmac_test_data *)dev->data)->test;

	if (!test->attached || !iommu_device_is_attached(dev))
		return EIO;
	return test->mode == 14 ? dma_set_mask_and_coherent(dev, UINT32_MAX) : 0;
}

static int stmmac_test_encode(void *context, dma_addr_t dma, size_t size,
			      dma_addr_t *out)
{
	struct stmmac_test *test = context;

	if (!size || dma > UINT64_MAX - test->offset)
		return ERANGE;
	*out = test->mode == 7 ? UINT64_C(0xfffffc00) : dma + test->offset;
	return 0;
}

static int stmmac_test_reset(stmmac_priv *priv)
{
	stmmac_test_for(priv)->resets++;
	return 0;
}

static int stmmac_test_post_reset(stmmac_priv *priv)
{
	struct stmmac_test *test = stmmac_test_for(priv);

	test->post_resets++;
	return stmmac_test_check(test, test->resets == test->post_resets && !test->inits &&
				     !priv->rx_desc && !priv->tx_desc,
				"platform restore follows reset before DMA setup") ? test->post_reset_error : EIO;
}

static int stmmac_test_init(stmmac_priv *priv)
{
	struct stmmac_test *test = stmmac_test_for(priv);

	test->inits++;
	if (test->bad_io)
		stmmac_write(priv, priv->mmio_size, 0xdeadbeef);
	if (!stmmac_test_check(
		    test,
		    priv->rx_desc_hw == priv->rx_desc_dma + test->offset &&
			    priv->tx_desc_hw ==
				    priv->tx_desc_dma + test->offset,
		    "hardware ring bases use encoded addresses while DMA records keep D"))
		return EIO;
	return 0;
}

static int stmmac_test_start(stmmac_priv *priv)
{
	struct stmmac_test *test = stmmac_test_for(priv);

	test->starts++;
	return test->start_error;
}

static int stmmac_test_stop(stmmac_priv *priv)
{
	struct stmmac_test *test = stmmac_test_for(priv);

	__atomic_add_fetch(&test->stops, 1, __ATOMIC_RELAXED);
	return test->stop_error;
}

static void stmmac_test_tx(stmmac_priv *priv, dma_addr_t tail)
{
	stmmac_test_for(priv)->tx_tail = tail;
}

static uint32_t stmmac_test_status(stmmac_priv *priv, uint32_t causes)
{
	struct stmmac_test *test = stmmac_test_for(priv);
	uint32_t result = test->pending & causes;

	test->pending &= ~causes;
	test->scopes |= causes;
	return result;
}

static void stmmac_test_mac(stmmac_priv *priv, const uint8_t mac[6])
{
	(void)priv;
	(void)mac;
}

static void stmmac_test_filter(stmmac_priv *priv, uint32_t flags)
{
	(void)priv;
	(void)flags;
}

static int stmmac_test_link_speed(stmmac_priv *priv, int speed)
{
	struct stmmac_test *test = stmmac_test_for(priv);

	task *owner = __atomic_load_n(&test->link_task, __ATOMIC_ACQUIRE);

	(void)speed;
	if (owner && task_current() == owner) {
		__atomic_store_n(&test->link_ready, 1, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&test->link_release, __ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	return 0;
}

static int stmmac_test_link_worker(void *context)
{
	struct stmmac_test *test = context;
	stmmac_priv *priv = test->mac_dev->data;

	stmmac_adjust_link(priv->netdev, priv->phydev);
	return 0;
}

static int stmmac_test_stop_worker(void *context)
{
	struct stmmac_test *test = context;
	stmmac_priv *priv = test->mac_dev->data;

	return netdev_set_up(priv->netdev, false);
}

static int stmmac_test_teardown(stmmac_priv *priv)
{
	stmmac_test_for(priv)->teardowns++;
	return 0;
}

static void stmmac_test_cleanup(stmmac_priv *priv)
{
	stmmac_test_for(priv)->cleanups++;
}

static const stmmac_hw_ops stmmac_test_hw = {
	.name = "RAM MAC",
	.descriptor_v4 = true,
	.dma_64bit = true,
	.tail_32bit = true,
	.min_mmio_size = 0x100,
	.reset = stmmac_test_reset,
	.init = stmmac_test_init,
	.start_checked = stmmac_test_start,
	.quiesce = stmmac_test_stop,
	.kick_tx = stmmac_test_tx,
	.irq_status_masked = stmmac_test_status,
	.set_mac = stmmac_test_mac,
	.set_filter = stmmac_test_filter,
};

static const struct stmmac_dma_config stmmac_test_dma = {
	.tx_coal_frames = 16,
};

static const stmmac_platform_data stmmac_test_platform = {
	.ops = &stmmac_test_hw,
	.dma_config = &stmmac_test_dma,
	.post_reset = stmmac_test_post_reset,
	.fix_mac_speed = stmmac_test_link_speed,
	.teardown = stmmac_test_teardown,
	.cleanup = stmmac_test_cleanup,
};

static struct stmmac_resources stmmac_test_resources(struct stmmac_test *test)
{
	static const uint8_t mac[] = { 2, 0x55, 0x66, 0x77, 0x88, 0x99 };
	struct stmmac_resources resources = {
		.base = test->registers,
		.length = sizeof(test->registers),
		.dma_dev = test->dma_dev,
		.dma_mask = test->mode == 14 ? UINT32_MAX : TEST_MASK,
		.firmware = { .fdt = &test->tree,
			      .node = fdt_path_offset(test->tree, "/mac") },
		.irq_count = 3,
		.mac_address = mac,
		.encode_dma = stmmac_test_encode,
		.encode_context = test,
	};

	if (test->mode == 1)
		resources.encode_dma = NULL;
	for (unsigned int i = 0; i < 3; i++)
		resources.irqs[i] = (struct stmmac_irq_resource){
			.irq = test->irq[i],
			.type = IRQ_TYPE_LEVEL_HIGH,
			.causes = i == 0 ? STMMAC_IRQ_RX :
				  i == 1 ? STMMAC_IRQ_TX :
					   STMMAC_IRQ_EVENT | STMMAC_IRQ_FATAL,
		};
	return resources;
}

static int stmmac_test_mac_probe(device *dev)
{
	struct stmmac_test *test =
		((struct stmmac_test_data *)dev->parent->data)->test;
	struct stmmac_resources resources = stmmac_test_resources(test);

	return test->mode == 6 ?
		       stmmac_probe(dev, &test->platform) :
		       stmmac_probe_resources(dev, &test->platform, &resources);
}

static const driver stmmac_test_provider_driver = {
	.id = "stmmac-ram-provider",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct stmmac_test_data),
	.probe = stmmac_test_provider_probe,
	.remove = stmmac_test_provider_remove,
};

static const driver stmmac_test_dma_driver = {
	.id = "stmmac-ram-dma",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct stmmac_test_data),
	.probe = stmmac_test_dma_probe,
};

static const driver stmmac_test_mac_driver = {
	.id = "stmmac-ram-mac",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(stmmac_priv),
	.probe = stmmac_test_mac_probe,
	.remove = stmmac_remove,
};

static int stmmac_test_prepare(struct stmmac_test *test)
{
	fdt32_t spec[] = { cpu_to_fdt32(0x7f010001), cpu_to_fdt32(0x620) };
	int provider, consumer, mac, fixed, r;

	test->tree = test->fdt_space;
	if (fdt_create_empty_tree(test->tree, sizeof(test->fdt_space)))
		return EIO;
	provider = fdt_add_subnode(test->tree, 0, "provider");
	if (provider < 0 ||
	    fdt_setprop_u32(test->tree, provider, "phandle", 0x7f010001) ||
	    fdt_setprop_u32(test->tree, provider, "#iommu-cells", 1))
		return EIO;
	consumer = fdt_add_subnode(test->tree, 0, "dma");
	if (consumer < 0 ||
	    fdt_setprop(test->tree, consumer, "iommus", spec, sizeof(spec)))
		return EIO;
	if (test->mode == 1 &&
	    fdt_setprop(test->tree, consumer, "dma-coherent", NULL, 0))
		return EIO;
	mac = fdt_add_subnode(test->tree, 0, "mac");
	if (mac < 0 || fdt_setprop_string(test->tree, mac, "phy-mode", "gmii"))
		return EIO;
	fixed = fdt_add_subnode(test->tree, mac, "fixed-link");
	if (fixed < 0 || fdt_setprop_u32(test->tree, fixed, "speed", 1000) ||
	    fdt_setprop(test->tree, fixed, "full-duplex", NULL, 0))
		return EIO;
	if (test->mode == 6) {
		provider = fdt_path_offset(test->tree, "/provider");
		mac = fdt_path_offset(test->tree, "/mac");
		if (fdt_setprop(test->tree, provider, "interrupt-controller",
				NULL, 0) ||
		    fdt_setprop_u32(test->tree, provider, "#interrupt-cells",
				    1) ||
		    fdt_setprop_u32(test->tree, mac, "interrupt-parent",
				    0x7f010001) ||
		    fdt_setprop_u32(test->tree, mac, "interrupts", 0))
			return EIO;
	}
	if (test->mode == 9 &&
	    fdt_setprop_string(test->tree, fdt_path_offset(test->tree, "/mac"),
			       "status", "disabled"))
		return EIO;
	if (test->mode == 10 &&
	    fdt_setprop_string(test->tree,
			       fdt_path_offset(test->tree, "/mac/fixed-link"),
			       "status", "disabled"))
		return EIO;
	test->provider_dev =
		device_create_by_driver(&stmmac_test_provider_driver);
	test->dma_dev = device_create_by_driver(&stmmac_test_dma_driver);
	test->mac_dev = device_create_by_driver(&stmmac_test_mac_driver);
	if (!test->provider_dev || !test->dma_dev || !test->mac_dev)
		return ENOMEM;
	((struct stmmac_test_data *)test->provider_dev->data)->test = test;
	((struct stmmac_test_data *)test->dma_dev->data)->test = test;
	snprintf(test->provider_dev->id, sizeof(test->provider_dev->id),
		 "stmmac-provider-%u", test->serial);
	snprintf(test->dma_dev->id, sizeof(test->dma_dev->id), "stmmac-dma-%u",
		 test->serial);
	snprintf(test->mac_dev->id, sizeof(test->mac_dev->id), "stmmac-mac-%u",
		 test->serial);
	test->provider_dev->of = (of_node) {
		.fdt = &test->tree,
		.node = fdt_path_offset(test->tree, "/provider"),
	};
	test->dma_dev->of = (of_node) {
		.fdt = &test->tree,
		.node = fdt_path_offset(test->tree, "/dma"),
	};
	if (test->mode == 6) {
		test->mac_dev->of = (of_node) {
			.fdt = &test->tree,
			.node = fdt_path_offset(test->tree, "/mac"),
		};
		test->mac_dev->res = zalloc(sizeof(device_mem));
		if (!test->mac_dev->res)
			return ENOMEM;
		*test->mac_dev->res = (device_mem) {
			.base = (uintptr_t)test->registers,
			.real = 0x10000000,
			.length = sizeof(test->registers),
		};
	}
	r = device_register(drv_system, test->provider_dev);
	if (!r)
		r = driver_call_probe(test->provider_dev);
	if (!r)
		r = device_register(test->provider_dev, test->dma_dev);
	if (!r)
		r = driver_call_probe(test->dma_dev);
	if (!r && test->mode == 21)
		test->dma_dev->of = (of_node) { 0 };
	if (!r)
		r = device_register(test->dma_dev, test->mac_dev);
	return r;
}

static int stmmac_test_retire(struct stmmac_test *test)
{
	int r;

	__atomic_store_n(&test->link_release, 1, __ATOMIC_RELEASE);
	if (test->link_task) {
		r = task_join(test->link_task, NULL);
		if (r)
			return r;
		__atomic_store_n(&test->link_task, NULL, __ATOMIC_RELEASE);
	}
	if (test->stop_task) {
		r = task_join(test->stop_task, NULL);
		if (r)
			return r;
		test->stop_task = NULL;
	}
	test->stop_error = test->start_error = test->irq_enable_error = 0;
	test->fail_unmap = 0;
	for (unsigned int i = 0; i < 3; i++) {
		device *dev = i == 0 ? test->mac_dev :
			      i == 1 ? test->dma_dev :
				       test->provider_dev;

		if (!dev || (!dev->parent && !dev->unregistering))
			continue;
		r = device_unregister(dev);
		if (r)
			return r;
	}
	return 0;
}

static int stmmac_test_start_worker(task **out, const char *name,
				    int (*run)(void *),
				    struct stmmac_test *test)
{
	task *worker = task_create_kernel_ex(name, run, test,
					     TASK_PRIORITY_DEFAULT, false);
	int r;

	if (!worker)
		return ENOMEM;
	__atomic_store_n(out, worker, __ATOMIC_RELEASE);
	r = task_start(worker);
	if (r) {
		__atomic_store_n(out, NULL, __ATOMIC_RELEASE);
		task_free(worker);
	}
	return r;
}

static int stmmac_test_run(struct stmmac_test *test)
{
	stmmac_priv *priv;
	struct stmmac_resources resources;
	void *held;
	dma_addr_t dma;
	unsigned int before;
	int r = EIO, cleanup;

	mac_require(!stmmac_test_prepare(test),
		    "probe actual RAM provider and original DMA device");
	priv = test->mac_dev->data;
	resources = stmmac_test_resources(test);
	if (test->mode == 20) {
		test->post_reset_error = EIO;
		mac_require(driver_call_probe(test->mac_dev) == EIO &&
			    !priv->initialized && test->resets == 1 &&
			    test->post_resets == 1 && !test->maps &&
			    !test->inits && !test->starts && !priv->netdev &&
			    !priv->mdiobus && test->teardowns == 1,
			    "platform restore failure rolls back before DMA, MDIO or netdevice publication");
		test->post_reset_error = 0;
		mac_require(!driver_call_probe(test->mac_dev) &&
			    priv->initialized && test->resets == 2 &&
			    test->post_resets == 2 && test->inits == 1 &&
			    test->starts == 1 && test->teardowns == 1,
			    "retry restores platform state again before publishing the MAC");
		mac_require(!driver_call_remove(test->mac_dev) &&
			    !priv->initialized && test->maps == test->unmaps &&
			    test->teardowns == 2,
			    "successful retry retires every DMA mapping and platform lease");
		r = 0;
		goto out;
	}
	if (test->mode == 4)
		test->start_error = EIO, test->stop_error = ETIMEDOUT;
	if (test->mode == 5)
		test->bad_io = true;
	if (test->mode == 12) {
		struct stmmac_resources invalid = resources;

		invalid.length = 0xff;
		mac_require(
			stmmac_probe_resources(test->mac_dev,
					       &stmmac_test_platform,
					       &invalid) == EINVAL,
			"short explicit MMIO is rejected before side effects");
		invalid = resources;
		invalid.irqs[1].irq = invalid.irqs[0].irq;
		mac_require(
			stmmac_probe_resources(test->mac_dev,
					       &stmmac_test_platform,
					       &invalid) == EINVAL,
			"duplicate IRQ resources cannot publish two actions");
		invalid = resources;
		invalid.irqs[1].causes = STMMAC_IRQ_RX;
		mac_require(
			stmmac_probe_resources(test->mac_dev,
					       &stmmac_test_platform,
					       &invalid) == EINVAL &&
				!priv->initialized && !test->resets &&
				!test->maps,
			"overlapping source scopes fail without clocks, DMA or reset");
		r = 0;
		goto out;
	}
	if (test->mode == 17) {
		r = stmmac_test_descriptor_invalid(test, &resources);
		goto out;
	}
	if (test->mode == 18 || test->mode == 19) {
		mac_require(
			driver_call_probe(test->mac_dev) == ERANGE &&
				!priv->initialized && !test->inits &&
				test->maps == test->unmaps,
			"descriptor and DMA-engine address widths both bound encoded spans");
		r = 0;
		goto out;
	}
	if (test->mode == 13) {
		mac_require(
			driver_call_probe(test->mac_dev) == ENOTSUP &&
				!priv->initialized && !test->resets &&
				!test->maps,
			"explicit backends require IRQ control that can report hardware failures");
		r = 0;
		goto out;
	}
	if (test->mode == 8) {
		test->irq_enable_error = EIO;
		mac_require(
			driver_call_probe(test->mac_dev) == EIO &&
				!priv->initialized && !test->enabled &&
				test->maps == test->unmaps && test->starts == 1,
			"checked IRQ admission failure reaches rollback without a live netdevice");
		r = 0;
		goto out;
	}
	if (test->mode == 9 || test->mode == 10) {
		mac_require(
			driver_call_probe(test->mac_dev) == ENODEV &&
				!priv->initialized &&
				test->maps == test->unmaps && !test->starts &&
				(test->mode == 10 || !test->resets),
			"disabled consumer or fixed PHY never becomes an active network device");
		r = 0;
		goto out;
	}
	if (test->mode == 7) {
		mac_require(
			driver_call_probe(test->mac_dev) == ERANGE &&
				!priv->initialized && !test->inits &&
				test->maps == test->unmaps,
			"ring one-past tail cannot cross its fixed upper32bit address");
		r = 0;
		goto out;
	}
	if (test->mode == 4) {
		mac_require(
			driver_call_probe(test->mac_dev) == ETIMEDOUT &&
				priv->hw_active && priv->initialized &&
				dma_device_has_mappings(test->dma_dev),
			"failed start and failed checked rollback retain the hardware and buffers");
		mac_require(stmmac_probe_resources(test->mac_dev,
						   &stmmac_test_platform,
						   &resources) == EBUSY,
			    "reprobe cannot overwrite failed initialization");
		r = 0;
		goto out;
	}
	if (test->mode == 5) {
		mac_require(
			driver_call_probe(test->mac_dev) == EFAULT &&
				!priv->initialized &&
				!dma_device_has_mappings(test->dma_dev),
			"out-of-window backend write fails before corrupting adjacent memory");
		r = 0;
		goto out;
	}
	mac_require(
		!driver_call_probe(test->mac_dev),
		"common probe uses explicit resources without child OF or res");
	if (test->mode == 6) {
		mac_require(
			priv->platform_resources &&
				priv->dma_dev == test->mac_dev &&
				priv->irq_count == 1 && priv->opened &&
				!test->maps &&
				priv->rx_desc_hw == priv->rx_desc_dma,
			"legacy platform adapter retains its own resources and identity addressing");
		r = 0;
		goto out;
	}
	mac_require(
		!test->mac_dev->res && !of_node_get_fdt(&test->mac_dev->of) &&
			priv->dma_dev == test->dma_dev &&
			priv->dma_dev != priv->dev && priv->phydev &&
			priv->phydev->fixed && priv->hw_active &&
			priv->opened && test->maps ==
				STMMAC_RX_RING_SIZE + STMMAC_TX_RING_SIZE + 3U &&
			test->attached &&
			iommu_iova_to_phys_device(
				test->dma_dev, priv->rx_desc_dma) != UINT64_MAX,
		"original DMA identity and separate fixed-link consumer drive real native lifecycles");
	mac_require(
		dma_is_coherent_allocation(test->dma_dev, priv->rx_desc_dma,
			STMMAC_RX_RING_SIZE * sizeof(stmmac_desc)) &&
		dma_is_coherent_allocation(test->dma_dev, priv->tx_desc_dma,
			STMMAC_TX_RING_SIZE * sizeof(stmmac_desc)) &&
		dma_is_coherent_allocation(test->dma_dev, priv->rx_buf[0].dma,
			STMMAC_BUFFER_SIZE) &&
		dma_is_coherent_allocation(test->dma_dev,
			priv->rx_buf[STMMAC_RX_RING_SIZE - 1].dma, STMMAC_BUFFER_SIZE) &&
		dma_is_coherent_allocation(test->dma_dev, priv->tx_buf[0].dma,
			STMMAC_BUFFER_SIZE) &&
		dma_is_coherent_allocation(test->dma_dev,
			priv->tx_buf[STMMAC_TX_RING_SIZE - 1].dma, STMMAC_BUFFER_SIZE),
		"rings and packet buffers retain coherent DMA allocation ownership");
	mac_require(
		priv->rx_desc_coherent == (test->mode != 21) &&
		priv->tx_desc_coherent == (test->mode != 21) &&
		dma_coherent_is_cpu_coherent(test->dma_dev, priv->rx_desc) ==
			priv->rx_desc_coherent &&
		!dma_coherent_is_cpu_coherent(test->provider_dev, priv->rx_desc) &&
		!dma_coherent_is_cpu_coherent(test->dma_dev, NULL),
		"allocation CPU coherency selects barriers or cached synchronization");
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE + STMMAC_TX_RING_SIZE; i++) {
		stmmac_buffer *buffer = i < STMMAC_RX_RING_SIZE ?
			&priv->rx_buf[i] : &priv->tx_buf[i - STMMAC_RX_RING_SIZE];

		mac_require(buffer->cpu_coherent == (test->mode != 21) &&
			    dma_coherent_is_cpu_coherent(test->dma_dev, buffer->cpu) ==
				buffer->cpu_coherent,
			    "each packet allocation retains its own CPU coherency");
	}
	if ((test->mode >= 14 && test->mode <= 16) || test->mode == 21) {
		r = stmmac_test_descriptors(test);
		if (r)
			goto out;
	}
	if (test->mode == 0) {
		uint8_t packet[60];
		void *cpu = NULL;
		dma_addr_t raw = 0;
		bool encoded = false;
		uintn_t flags;

		mac_require(priv->netdev->speed == 1000 &&
			    priv->netdev->duplex == NETDEV_DUPLEX_FULL,
			    "validated PHY link publishes speed and duplex");
		priv->phydev->link = false;
		stmmac_adjust_link(priv->netdev, priv->phydev);
		mac_require(priv->netdev->speed == NETDEV_SPEED_UNKNOWN &&
			    priv->netdev->duplex == NETDEV_DUPLEX_UNKNOWN,
			    "link down clears the published speed and duplex");
		priv->phydev->link = true;
		stmmac_adjust_link(priv->netdev, priv->phydev);
		for (unsigned int i = 0; i < sizeof(packet); i++)
			packet[i] = i ^ 0xa7;
		mac_require(
			!priv->netdev->ops->start_xmit(priv->netdev, packet,
						       sizeof(packet)),
			"native TX path prepares a packet through the explicit-resource MAC");
		flags = spinlock_lock_irqsave(&priv->state_lock);
		for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++) {
			stmmac_buffer *buffer = &priv->tx_buf[i];
			stmmac_desc *desc = &priv->tx_desc[i];

			if (memcmp(buffer->cpu, packet, sizeof(packet)))
				continue;
			cpu = buffer->cpu;
			raw = buffer->dma;
			encoded = desc->des0 == (uint32_t)buffer->hw &&
				  desc->des1 == (uint32_t)(buffer->hw >> 32) &&
				  (desc->des3 & BIT(31));
			break;
		}
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		mac_require(
			cpu && encoded &&
				dma_is_coherent_allocation(test->dma_dev, raw,
							   STMMAC_BUFFER_SIZE) &&
				iommu_iova_to_phys_device(test->dma_dev,
							  raw + 17) ==
					mm_virt_to_phys((uintn_t)cpu) + 17,
			"TX descriptor encodes A while original DMA device and IOMMU retain D");
	}
	if (test->mode == 11) {
		uint64_t start;
		bool opened = true;
		int result = -1;

		before = __atomic_load_n(&test->stops, __ATOMIC_ACQUIRE);
		mac_require(!stmmac_test_start_worker(
				    &test->link_task, "stmmac-link-hold",
				    stmmac_test_link_worker, test),
			    "start real link callback worker");
		start = timer_read_milliseconds();
		while (!__atomic_load_n(&test->link_ready, __ATOMIC_ACQUIRE) &&
		       timer_read_milliseconds() - start < 500)
			task_msleep(1);
		mac_require(test->link_ready,
			    "link callback owns the runtime transition mutex");
		mac_require(!stmmac_test_start_worker(
				    &test->stop_task, "stmmac-stop-wait",
				    stmmac_test_stop_worker, test),
			    "start concurrent network stop");
		start = timer_read_milliseconds();
		while (opened && timer_read_milliseconds() - start < 500) {
			uintn_t flags =
				spinlock_lock_irqsave(&priv->state_lock);

			opened = priv->opened;
			spinlock_unlock_irqrestore(&priv->state_lock, flags);
			if (opened)
				task_msleep(1);
		}
		task_msleep(2);
		mac_require(
			!opened &&
				__atomic_load_n(&test->stops,
						__ATOMIC_ACQUIRE) == before &&
				priv->hw_active,
			"software closes admission but hardware stop waits for the active link callback");
		__atomic_store_n(&test->link_release, 1, __ATOMIC_RELEASE);
		mac_require(!task_join(test->link_task, &result) && !result,
			    "link callback completes");
		__atomic_store_n(&test->link_task, NULL, __ATOMIC_RELEASE);
		mac_require(!task_join(test->stop_task, &result) && !result,
			    "hardware stop follows link callback completion");
		test->stop_task = NULL;
		mac_require(!priv->hw_active &&
				    !netdev_set_up(priv->netdev, true),
			    "reopen after serialized stop");
	}
	if (test->mode == 2) {
		held = priv->rx_desc;
		before = test->inits;
		test->stop_error = ETIMEDOUT;
		mac_require(
			netdev_set_up(priv->netdev, false) == ETIMEDOUT &&
				priv->hw_active && !priv->opened &&
				priv->rx_desc == held &&
				priv->netdev->stop_pending,
			"failed hardware stop preserves rings after software opened becomes false");
		mac_require(
			netdev_set_up(priv->netdev, true) == ETIMEDOUT &&
				test->inits == before,
			"failed stop is retried before any ring reinitialization");
		test->stop_error = 0;
		mac_require(!netdev_set_up(priv->netdev, true) &&
				    test->inits == before + 1,
			    "successful checked stop permits a later reopen");
	}
	if (test->mode == 3) {
		held = priv->tx_buf[5].cpu;
		dma = priv->tx_buf[5].dma;
		test->fail_unmap = 6;
		mac_require(
			driver_call_remove(test->mac_dev) == EIO &&
				priv->initialized && !priv->hw_active &&
				!priv->tx_buf[0].cpu &&
				priv->tx_buf[5].cpu == held &&
				dma_is_coherent_allocation(test->dma_dev, dma,
							   STMMAC_BUFFER_SIZE) &&
				iommu_detach_device(test->dma_dev) == EBUSY &&
				!test->teardowns,
			"partial checked release preserves the first failing tuple and provider lease");
		test->fail_unmap = 0;
		mac_require(
			!driver_call_remove(test->mac_dev) &&
				!priv->initialized &&
				test->maps == test->unmaps &&
				test->teardowns == 1,
			"retry skips released buffers and completes exact native DMA retirement");
	} else {
		test->pending = STMMAC_IRQ_RX | STMMAC_IRQ_TX |
				STMMAC_IRQ_EVENT;
		mac_require(
			irq_dispatch_domain(test->interrupts, 0, 0) &&
				test->pending ==
					(STMMAC_IRQ_TX | STMMAC_IRQ_EVENT),
			"RX source acknowledgement leaves TX and EVENT pending");
		mac_require(
			irq_dispatch_domain(test->interrupts, 1, 0) &&
				irq_dispatch_domain(test->interrupts, 2, 0) &&
				!test->pending,
			"independent scoped IRQ contexts drain the remaining sources");
	}
	r = 0;
out:
	cleanup = stmmac_test_retire(test);
	if (cleanup) {
		stmmac_test_check(
			test, false,
			"failed cleanup retains fixture; stop later modes");
		return cleanup;
	}
	if (test->handler.registered) {
		cleanup = net_packet_handler_unregister(&test->handler);
		if (cleanup)
			return cleanup;
	}

	stmmac_test_check(
		test,
		!test->attached && test->domains == test->frees &&
			!test->interrupts && test->maps == test->unmaps,
		"all native mappings, actions, domains and actual provider references retire");
	return r;
}

static int stmmac_resource_selftest(void)
{
	unsigned int checks = 0, failures = 0;

	for (unsigned int mode = 0; mode < TEST_MODES; mode++) {
		struct stmmac_test *test = zalloc(sizeof(*test));
		int r;

		if (!test)
			return ENOMEM;
		test->serial = ++stmmac_serial;
		test->mode = mode;
		test->offset = mode == 1 || mode == 6 ? 0 : UINT64_C(1) << 36;
		test->hw = stmmac_test_hw;
		test->platform = stmmac_test_platform;
		test->platform.ops = &test->hw;
		stmmac_test_descriptor_configure(test);
		test->next = stmmac_tests;
		stmmac_tests = test;
		r = stmmac_test_run(test);
		checks += test->checks;
		failures += test->failures;
		log_info(
			"stmmac resource RAM mode %u: %u checks, %u failures, result %d",
			mode, test->checks, test->failures, r);
		if (r || failures)
			return r ? r : EIO;
	}
	log_info(
		"stmmac resource self test done: %u modes, %u checks, %u failures",
		TEST_MODES, checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(stmmac_resources, "stmmac-resources",
			 "explicit stmmac resources and cleanup",
			 stmmac_resource_selftest, SELFTEST_DEFAULT);
