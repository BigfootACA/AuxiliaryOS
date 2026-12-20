/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dma-handoff"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/sync.h>

static mutex handoff_lock = mutex_initiator("dma-handoff");
static device_dma_handoff *handoffs;
static bool engine_identity;
static device_dma_handoff_mode handoff_mode;

REGISTER_CMDLINE(dma_handoff_engine_identity) {
	.key = "dma_handoff.engine_identity=",
	.type = cmd_cb_bool,
	.target.boolean = &engine_identity,
	.val_len = sizeof(engine_identity),
};

device_dma_handoff_mode device_dma_handoff_get_mode(void)
{
	return __atomic_load_n(&handoff_mode, __ATOMIC_ACQUIRE);
}

void device_dma_handoff_set_mode(device_dma_handoff_mode mode)
{
	__atomic_store_n(&handoff_mode, mode, __ATOMIC_RELEASE);
}

bool device_dma_handoff_engine_identity(void)
{
	device_dma_handoff_mode mode = device_dma_handoff_get_mode();

	return mode == DEVICE_DMA_HANDOFF_IDENTITY ||
	       (mode == DEVICE_DMA_HANDOFF_DEFAULT && engine_identity);
}

static int dma_handoff_prepare(device_handoff_participant *participant, void **prepared)
{
	*prepared = participant->context;
	return 0;
}

static int dma_handoff_drain(device_handoff_participant *participant, void *prepared)
{
	(void)participant;
	(void)prepared;
	return 0;
}

static void dma_handoff_rollback(device_handoff_participant *participant, void *prepared)
{
	(void)participant;
	(void)prepared;
}

static void dma_handoff_release(device_handoff_participant *participant, void *prepared)
{
	(void)participant;
	(void)prepared;
}

static int dma_handoff_stop(device_handoff_participant *participant, void *prepared)
{
	device_dma_handoff *handoff = prepared;
	fdt tree;
	int error;

	(void)participant;
	if (!handoff || !handoff->dev)
		return EINVAL;
	if (handoff->stop) {
		error = handoff->stop(handoff->dev);
		if (error)
			return error;
	}
	__atomic_store_n(&handoff->dev->dma_stopped, true, __ATOMIC_RELEASE);
	error = dma_shutdown_unmap(handoff->dev);
	if (error || !iommu_device_is_attached(handoff->dev))
		return error;
	/*
	 * A DMA engine's next driver hands it ring and buffer addresses through
	 * its own IOMMU setup, as when the boot firmware never used it: the
	 * IOMMU's stop returns its streams unmapped.
	 */
	tree = of_node_get_fdt(&handoff->dev->of);
	if (!device_dma_handoff_engine_identity() && tree &&
	    fdt_getprop(tree, handoff->dev->of.node, "#dma-cells", NULL))
		return 0;
	/*
	 * The next owner programs this device with physical addresses: give its
	 * streams the untranslated context a booted OS inherits rather than keep
	 * a translated context whose tables are now empty.
	 */
	error = iommu_handoff_release(handoff->dev);
	/* DMA is stopped, but a pending translation flush cannot be handed over. */
	if (error == ETIMEDOUT)
		return error;
	if (error)
		dev_warn(handoff->dev, "cannot hand SMMU streams over untranslated: %s",
			 strerror(error));
	return 0;
}

static bool dma_handoff_owns_dma(device_handoff_participant *participant, void *prepared,
				 device *owner)
{
	device_dma_handoff *handoff = prepared;

	(void)participant;
	return handoff && handoff->dev == owner;
}

static const device_handoff_ops dma_handoff_ops = {
	.prepare = dma_handoff_prepare,
	.drain = dma_handoff_drain,
	.rollback = dma_handoff_rollback,
	.release = dma_handoff_release,
	.stop = dma_handoff_stop,
	.owns_dma = dma_handoff_owns_dma,
};

static device_dma_handoff *find_locked(device *dev)
{
	for (device_dma_handoff *at = handoffs; at; at = at->next)
		if (at->dev == dev)
			return at;
	return NULL;
}

static int register_phase(device_dma_handoff *handoff, device *dev, int (*stop)(device *dev),
			  device_dma_handoff *supplier, device_handoff_phase phase)
{
	device_dma_handoff *iommu;
	device *provider;
	int error;

	if (!handoff || !dev || !dev->id[0])
		return EINVAL;
	mutex_lock_uninterruptible(&handoff_lock);
	if (find_locked(dev)) {
		mutex_unlock(&handoff_lock);
		return EEXIST;
	}
	*handoff = (device_dma_handoff) {
		.participant = {
			.name = dev->id,
			.ops = &dma_handoff_ops,
			.context = handoff,
			.suppliers = handoff->suppliers,
			.phase = phase,
		},
		.dev = dev,
		.stop = stop,
	};
	/* Translation must outlive every DMA that goes through it. */
	provider = iommu_device_provider(dev);
	iommu = provider ? find_locked(provider) : NULL;
	if (iommu)
		handoff->suppliers[handoff->participant.supplier_count++] = &iommu->participant;
	if (supplier && supplier != iommu)
		handoff->suppliers[handoff->participant.supplier_count++] = &supplier->participant;
	error = device_handoff_register(&handoff->participant);
	if (!error) {
		handoff->next = handoffs;
		handoffs = handoff;
	} else {
		handoff->dev = NULL;
	}
	mutex_unlock(&handoff_lock);
	if (error)
		log_warn("%s: DMA handoff registration failed: %s", dev->id, strerror(error));
	return error;
}

int device_dma_handoff_register_after(device_dma_handoff *handoff, device *dev,
				      int (*stop)(device *dev), device_dma_handoff *supplier)
{
	return register_phase(handoff, dev, stop, supplier, DEVICE_HANDOFF_PRODUCER);
}

int device_dma_handoff_register(device_dma_handoff *handoff, device *dev,
				int (*stop)(device *dev))
{
	return register_phase(handoff, dev, stop, NULL, DEVICE_HANDOFF_PRODUCER);
}

int device_dma_handoff_register_translator(device_dma_handoff *handoff, device *dev,
					   int (*stop)(device *dev))
{
	return register_phase(handoff, dev, stop, NULL, DEVICE_HANDOFF_IOMMU);
}

int device_dma_handoff_unregister(device_dma_handoff *handoff)
{
	int error;

	if (!handoff || !handoff->dev)
		return EINVAL;
	mutex_lock_uninterruptible(&handoff_lock);
	error = device_handoff_unregister(&handoff->participant);
	if (!error) {
		device_dma_handoff **at = &handoffs;

		while (*at && *at != handoff)
			at = &(*at)->next;
		if (*at)
			*at = handoff->next;
		handoff->next = NULL;
		handoff->dev = NULL;
	}
	mutex_unlock(&handoff_lock);
	return error;
}
