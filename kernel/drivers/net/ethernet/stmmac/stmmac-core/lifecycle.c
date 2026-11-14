#define TAG "stmmac"
#include"stmmac-core.h"
#include<kernel/core/of.h>

static int stmmac_mdio_read(mii_bus*bus,int addr,int reg){
	stmmac_priv*priv=bus?bus->private:NULL;
	if(priv&&priv->hw->mdio_read)return priv->hw->mdio_read(priv,addr,reg);
	return -ENODEV;
}

static int stmmac_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	stmmac_priv*priv=bus?bus->private:NULL;
	if(priv&&priv->hw->mdio_write)
		return priv->hw->mdio_write(priv,addr,reg,value);
	return -ENODEV;
}

static int stmmac_mdio_read_c45(mii_bus *bus, int addr, int devad,
			       uint16_t reg)
{
	stmmac_priv *priv = bus->private;

	return priv->hw->mdio_read_c45(priv, addr, devad, reg);
}

static int stmmac_mdio_write_c45(mii_bus *bus, int addr, int devad,
				uint16_t reg, uint16_t value)
{
	stmmac_priv *priv = bus->private;

	return priv->hw->mdio_write_c45(priv, addr, devad, reg, value);
}

static bool stmmac_find_mdio_node(of_node *firmware, of_node *out)
{
	fdt tree;
	const char*property=NULL;
	const char*managed;
	uint32_t phandle;
	int child,length,parent;
	if (!firmware || !out)
		return false;
	*out = *firmware;
	tree = of_node_get_fdt(firmware);
	if (!tree)
		return true;
	if (fdt_getprop(tree, firmware->node, "phy-handle", &length))
		property="phy-handle";
	else if (fdt_getprop(tree, firmware->node, "phy", &length))
		property = "phy";
	if(property){
		of_node phy;
		if (of_read_u32(firmware, property, &phandle) != 0 || !phandle ||
		    of_find_node_by_phandle(firmware, phandle, &phy) != 0)
			return false;
		parent = of_parent_offset(tree, phy.node);
		if (parent < 0)
			return false;
		if (parent == firmware->node) {
			*out = *firmware;
			return true;
		}
		if (of_parent_offset(tree, parent) == firmware->node) {
			*out=(of_node){
				.fdt=phy.fdt,
				.node=parent,
			};
			return true;
		}
		/* Resolve an external PHY globally; never access it via DWMAC MDIO. */
		return false;
	}
	fdt_for_each_subnode(child, tree, firmware->node) {
		of_node node = {
			.fdt = firmware->fdt,
			.node = child,
		};
		if(of_is_enabled(&node)&&of_is_compatible(&node,"snps,dwmac-mdio")){
			*out=node;
			return true;
		}
	}
	if (of_subnode_offset(tree, firmware->node, "fixed-link") >= 0 ||
	    fdt_getprop(tree, firmware->node, "fixed-link", &length))
		return false;
	managed = fdt_getprop(tree, firmware->node, "managed", &length);
	if(managed&&length==(int)sizeof("in-band-status")&&!memcmp(managed,"in-band-status",sizeof("in-band-status")))return false;
	/* Legacy firmware may place PHY children directly below the MAC or rely
	 * on an anonymous scan of the controller's internal MDIO bus. */
	return true;
}

static bool stmmac_has_inband_link(of_node *firmware)
{
	char*managed;
	bool inband;
	if (!firmware)
		return false;
	managed = of_read_string(firmware, "managed", NULL);
	inband=managed&&!strcmp(managed,"in-band-status");
	free(managed);
	return inband;
}

static int stmmac_validate(const stmmac_platform_data *plat,
			   const struct stmmac_resources *resources,
			   bool platform)
{
	uint32_t covered = 0;
	of_node firmware;
	const struct stmmac_desc_ops *descs;

	if (!plat || !plat->ops || !resources || !resources->base ||
	    ((uintptr_t)resources->base & 3) || !resources->dma_dev ||
	    !resources->dma_mask || !resources->length ||
	    (uintptr_t)resources->base > UINTPTR_MAX - resources->length ||
	    resources->length < (plat->ops->min_mmio_size ?
					 plat->ops->min_mmio_size :
					 0x1000) ||
	    !resources->irq_count || resources->irq_count > STMMAC_MAX_IRQS)
		return EINVAL;
	if (resources->dma_mask & (resources->dma_mask + 1))
		return EINVAL;
	descs = stmmac_descriptor_ops(plat->ops);
	if ((descs->address_bits != 32 && descs->address_bits != 64) ||
	    descs->rx_buffer_size < ETH_FRAME_LEN + ETH_FCS_LEN ||
	    descs->rx_buffer_size > STMMAC_BUFFER_SIZE ||
	    descs->tx_max_size < ETH_FRAME_LEN || !descs->init_rx ||
	    !descs->init_tx || !descs->prepare_tx || !descs->owned ||
	    !descs->rx_status || !descs->tx_error)
		return EINVAL;
	if (!plat->ops->reset || !plat->ops->init ||
	    (!plat->ops->start && !plat->ops->start_checked) ||
	    (!plat->ops->stop && !plat->ops->quiesce) || !plat->ops->kick_tx ||
	    (!plat->ops->irq_status && !plat->ops->irq_status_masked) ||
	    !plat->ops->set_mac || !plat->ops->set_filter)
		return EINVAL;
	if (!!plat->ops->mdio_read_c45 != !!plat->ops->mdio_write_c45)
		return EINVAL;
	if ((!platform && (!plat->ops->quiesce || !plat->ops->start_checked)) ||
	    (resources->irq_count > 1 && !plat->ops->irq_status_masked))
		return ENOTSUP;
	firmware = resources->firmware;
	if (of_node_get_fdt(&firmware) &&
	    (firmware.node < 0 || !of_is_enabled(&firmware)))
		return ENODEV;
	if (resources->mac_address &&
	    !ethernet_address_valid(resources->mac_address))
		return EADDRNOTAVAIL;
	for (unsigned int i = 0; i < resources->irq_count; i++) {
		const struct stmmac_irq_resource *irq = &resources->irqs[i];

		if (irq->type != IRQ_TYPE_NONE && irq->type != IRQ_TYPE_EDGE_RISING &&
		    irq->type != IRQ_TYPE_EDGE_FALLING && irq->type != IRQ_TYPE_EDGE_BOTH &&
		    irq->type != IRQ_TYPE_LEVEL_HIGH && irq->type != IRQ_TYPE_LEVEL_LOW)
			return EINVAL;
		if (!irq->causes || (irq->causes & ~STMMAC_IRQ_ALL) ||
		    (covered & irq->causes & ~STMMAC_IRQ_FATAL))
			return EINVAL;
		irq_data *data = irq_get_data(irq->irq);
		if (!data)
			return ENXIO;
		if (!platform &&
		    (!data->chip || !data->chip->set_enabled_checked))
			return ENOTSUP;
		for (unsigned int j = 0; j < i; j++)
			if (resources->irqs[j].irq == irq->irq)
				return EINVAL;
		covered |= irq->causes;
	}
	return (covered & (STMMAC_IRQ_RX | STMMAC_IRQ_TX)) ==
			       (STMMAC_IRQ_RX | STMMAC_IRQ_TX) ?
		       0 :
		       EINVAL;
}

static int stmmac_probe_common(device *dev, const stmmac_platform_data *plat,
			       const struct stmmac_resources *resources,
			       bool platform)
{
	stmmac_priv *priv;
	net_device *netdev;
	of_node mdio_node;
	uint8_t mac[ETH_ALEN];
	bool inband, local_mdio;
	int r, cleanup, phy_error;

	if (!dev || !dev->data)
		return EINVAL;
	priv = dev->data;
	if (priv->initialized)
		return EBUSY;
	r = stmmac_validate(plat, resources, platform);
	if (r)
		return r;
	memzero(priv, sizeof(*priv));
	priv->dev = dev;
	priv->dma_dev = resources->dma_dev;
	priv->base = resources->base;
	priv->mmio_size = resources->length;
	priv->physical = resources->physical;
	priv->dma_mask = resources->dma_mask;
	priv->encode_dma = resources->encode_dma;
	priv->encode_context = resources->encode_context;
	priv->firmware_tree = of_node_get_fdt((of_node *)&resources->firmware);
	priv->firmware = (of_node){ .fdt = &priv->firmware_tree,
				    .node = resources->firmware.node };
	priv->plat = plat;
	priv->hw = plat->ops;
	priv->descs = stmmac_descriptor_ops(priv->hw);
	priv->platform_resources = platform;
	priv->irq_count = resources->irq_count;
	for (unsigned int i = 0; i < priv->irq_count; i++) {
		priv->irqs[i].priv = priv;
		priv->irqs[i].resource = resources->irqs[i];
	}
	priv->irq = resources->irqs[0].irq;
	priv->irq_type = resources->irqs[0].type;
	if (resources->mac_address) {
		memcpy(priv->initial_mac, resources->mac_address, ETH_ALEN);
		priv->mac_supplied = true;
	}
	spinlock_init(&priv->state_lock);
	mutex_init(&priv->link_lock, "stmmac-link");
	priv->rx_wait = (wait_queue)wait_queue_initiator("stmmac-rx");
	priv->initialized = true;
	if (platform) {
		priv->clock = clk_get_optional(dev, "stmmaceth");
		if (!priv->clock && errno) {
			r = errno;
			goto fail_release;
		}
		if (!priv->clock) {
			priv->clock = clk_get_optional(dev, NULL);
			if (!priv->clock && errno) {
				r = errno;
				goto fail_release;
			}
		}
		if (priv->clock) {
			r = clk_prepare_enable(priv->clock);
			if (r)
				goto fail_release;
			priv->clock_enabled = true;
		}
		priv->reset = reset_control_get_optional(dev, "stmmaceth");
		if (!priv->reset && errno) {
			r = errno;
			goto fail_release;
		}
		if (priv->reset) {
			r = reset_control_reset(priv->reset);
			if (r)
				goto fail_release;
		}
		r = pinctrl_apply_default(dev);
		if (r && r != ENOENT)
			goto fail_release;
	}
	if (plat->setup) {
		r = plat->setup(priv);
		if (r)
			goto fail_release;
	}
	priv->hw_active = true;
	r = priv->hw->reset(priv);
	if (r)
		goto fail_release;
	if (plat->post_reset) {
		r = plat->post_reset(priv);
		if (r)
			goto fail_release;
	}
	r = __atomic_load_n(&priv->io_error, __ATOMIC_ACQUIRE);
	if (r)
		goto fail_release;
	priv->hw_active = false;
	r = stmmac_alloc_dma(priv);
	if (r)
		goto fail_release;
	for (unsigned int i = 0; i < priv->irq_count; i++) {
		struct stmmac_irq_context *context = &priv->irqs[i];
		irq_data *data = irq_get_data(context->resource.irq);

		r = irq_register(context->resource.irq, stmmac_irq, context,
				 "stmmac");
		if (r)
			goto fail_release;
		context->claimed = true;
		if (context->resource.type != IRQ_TYPE_NONE &&
		    (platform || !data ||
		     data->type != context->resource.type ||
		     (data->chip && data->chip->set_type))) {
			r = irq_set_type(context->resource.irq,
					 context->resource.type);
			if (r)
				goto fail_release;
		}
	}
	local_mdio = stmmac_find_mdio_node(&priv->firmware, &mdio_node);
	if (local_mdio) {
		priv->mdiobus = mdiobus_alloc();
		if (!priv->mdiobus) {
			r = ENOMEM;
			goto fail_release;
		}
		priv->mdiobus->parent = dev;
		priv->mdiobus->private = priv;
		priv->mdiobus->read = stmmac_mdio_read;
		priv->mdiobus->write = stmmac_mdio_write;
		if (priv->hw->mdio_read_c45) {
			priv->mdiobus->read_c45 = stmmac_mdio_read_c45;
			priv->mdiobus->write_c45 = stmmac_mdio_write_c45;
		}
		strlcpy(priv->mdiobus->name, "stmmac MDIO",
			sizeof(priv->mdiobus->name));
		snprintf(priv->mdiobus->id, sizeof(priv->mdiobus->id),
			 "%s-mdio", dev->id);
		priv->mdiobus->of_node = mdio_node;
		r = mdiobus_register(priv->mdiobus);
		if (r)
			goto fail_release;
	}
	netdev = netdev_alloc(sizeof(stmmac_priv *), "eth%d",
			      &stmmac_netdev_ops);
	if (!netdev) {
		r = ENOMEM;
		goto fail_release;
	}
	*(stmmac_priv **)netdev_priv(netdev) = priv;
	priv->netdev = netdev;
	netdev->parent = dev;
	netdev->type = ARPHRD_ETHER;
	netdev->flags = NETDEV_F_BROADCAST | NETDEV_F_MULTICAST;
	netdev->mtu = ETH_DATA_LEN;
	stmmac_read_mac(priv, mac);
	r = netdev_set_address(netdev, mac, ETH_ALEN);
	if (r)
		goto fail_release;
	priv->phydev = of_phy_connect_node(&priv->firmware, netdev,
					   priv->mdiobus, stmmac_adjust_link);
	phy_error = priv->phydev ? 0 : (errno ? errno : ENODEV);
	inband = stmmac_has_inband_link(&priv->firmware);
	if (!priv->phydev) {
		r = inband ? ENOTSUP : phy_error;
		goto fail_release;
	}
	r = netdev_register(netdev);
	if (r)
		goto fail_release;
	priv->rx_worker = task_create_kernel_ex("stmmac-rx", stmmac_rx_worker,
						priv, TASK_PRIORITY_DEFAULT,
						false);
	if (!priv->rx_worker) {
		r = errno ? errno : ENOMEM;
		goto fail_release;
	}
	r = task_start(priv->rx_worker);
	if (r) {
		task_free(priv->rx_worker);
		priv->rx_worker = NULL;
		goto fail_release;
	}
	r = netdev_set_up(netdev, true);
	if (r)
		goto fail_release;
	dev_info(dev,
		 "%s %s at %#llx, %u IRQs, MAC %02x:%02x:%02x:%02x:%02x:%02x",
		 netdev->name, priv->hw->name,
		 (unsigned long long)priv->physical, priv->irq_count, mac[0],
		 mac[1], mac[2], mac[3], mac[4], mac[5]);
	return 0;
fail_release:
	cleanup = stmmac_remove(dev);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	return r < 0 ? -r : r;
}

int stmmac_probe_resources(device *dev, const stmmac_platform_data *plat,
			   const struct stmmac_resources *resources)
{
	return stmmac_probe_common(dev, plat, resources, false);
}

int stmmac_probe(device *dev, const stmmac_platform_data *plat)
{
	struct stmmac_resources resources = { 0 };
	int r;

	if (!dev || !dev->data || !dev->res || !plat || !plat->ops)
		return EINVAL;
	if (((stmmac_priv *)dev->data)->initialized)
		return EBUSY;
	if (dev->res->length > SIZE_MAX)
		return ERANGE;
	resources.base = (void *)(uintptr_t)dev->res->base;
	resources.length = dev->res->length;
	resources.physical = dev->res->real;
	resources.dma_dev = dev;
	resources.dma_mask = plat->ops->dma_64bit ? UINT64_MAX : UINT32_MAX;
	resources.firmware = dev->of;
	resources.irq_count = 1;
	resources.irqs[0].causes = STMMAC_IRQ_ALL;
	r = of_irq_get(&dev->of, 0, &resources.irqs[0].irq,
		       &resources.irqs[0].type);
	if (r)
		return r;
	return stmmac_probe_common(dev, plat, &resources, true);
}

int stmmac_remove(device *dev)
{
	stmmac_priv *priv = dev ? dev->data : NULL;
	net_device *netdev;
	uintn_t flags;
	int r;

	if (!priv)
		return EINVAL;
	if (!priv->initialized)
		return 0;
	priv->removing = true;
	netdev = priv->netdev;
	if (netdev && netdev->registered) {
		r = netdev_unregister(netdev);
		if (r)
			return r;
	}
	r = stmmac_quiesce(priv);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	priv->stopping = true;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (priv->rx_worker) {
		r = task_join(priv->rx_worker, NULL);
		if (r)
			return r;
		priv->rx_worker = NULL;
	}
	if (priv->phydev) {
		r = phy_disconnect(priv->phydev);
		if (r)
			return r;
		phy_device_put(priv->phydev);
		priv->phydev = NULL;
	}
	if (priv->mdiobus) {
		if (priv->mdiobus->registered || priv->mdiobus->unregistering) {
			r = mdiobus_unregister(priv->mdiobus);
			if (r)
				return r;
		}
		mdiobus_free(priv->mdiobus);
		priv->mdiobus = NULL;
	}
	for (unsigned int i = 0; i < priv->irq_count; i++) {
		struct stmmac_irq_context *context = &priv->irqs[i];

		if (!context->claimed)
			continue;
		r = irq_unregister_handler(context->resource.irq, stmmac_irq,
					   context);
		if (r && r != ENOENT)
			return r;
		context->claimed = false;
	}
	r = stmmac_free_dma(priv);
	if (r)
		return r;
	if (priv->plat->teardown) {
		r = priv->plat->teardown(priv);
		if (r)
			return r;
	}
	if (priv->plat->cleanup)
		priv->plat->cleanup(priv);
	reset_control_put(priv->reset);
	priv->reset = NULL;
	if (priv->clock_enabled) {
		clk_disable_unprepare(priv->clock);
		priv->clock_enabled = false;
	}
	clk_put(priv->clock);
	priv->clock = NULL;
	if (netdev)
		*(stmmac_priv **)netdev_priv(netdev) = NULL;
	priv->netdev = NULL;
	if (netdev)
		netdev_put(netdev);
	priv->initialized = false;
	return 0;
}
