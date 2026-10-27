// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 RISCstar Solutions Corporation.
 * Derived from code with these copyrights:
 * Copyright (C) 2011-2012 Vayavya Labs Pvt Ltd
 * Copyright (C) 2025 Toshiba Electronic Devices & Storage Corporation
 */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <kernel/mm/mmio.h>
#include <platform.h>
#include "tc956x-private.h"

#define MSI_OUT_EN 0x00U
#define MSI_MASK_SET 0x08U
#define MSI_MASK_CLR 0x0cU
#define MSI_INT_STS 0x10U
#define MSI_ROUTE 0x20U
#define MSI_EVENT 0x68U
#define MSI_WINDOW 0x6cU
#define MSI_SOURCES TC956X_IRQ_VALID_MASK
#define MSI_IRQ_POLLS 256U
#define MSI_STOP_POLLS 10000U

static int tc956x_msigen_wait(struct tc956x_msigen *msigen, unsigned int polls)
{
	while (polls--) {
		if (!(mmio_read32(msigen->base + MSI_EVENT) & BIT(0)))
			return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int tc956x_msigen_mask(irq_data *data, bool enable)
{
	struct tc956x_msigen *msigen = data->chip_data;
	uint32_t value;
	uintn_t flags;
	int r = 0;

	if (data->hwirq >= TC956X_IRQ_COUNT || !(MSI_SOURCES & BIT(data->hwirq)))
		return EINVAL;
	flags = spinlock_lock_irqsave(&msigen->lock);
	if (enable && (msigen->closing || msigen->error)) {
		r = msigen->error ? msigen->error : EBUSY;
		goto out;
	}
	if (tc956x_msigen_wait(msigen, MSI_IRQ_POLLS)) {
		__atomic_store_n(&msigen->error, ETIMEDOUT, __ATOMIC_RELEASE);
		r = ETIMEDOUT;
		goto out;
	}
	value = mmio_read32(msigen->base + MSI_OUT_EN);
	if (enable)
		value |= BIT(data->hwirq);
	else
		value &= ~BIT(data->hwirq);
	mmio_write32(msigen->base + MSI_OUT_EN, value);
	if (mmio_read32(msigen->base + MSI_OUT_EN) != value) {
		__atomic_store_n(&msigen->error, EIO, __ATOMIC_RELEASE);
		r = EIO;
	}
out:
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	if (r && msigen->domain) {
		(void)irq_domain_close(msigen->domain);
		irq_disable(msigen->parent_irq);
	}
	return r;
}

static void tc956x_msigen_enable(irq_data *data)
{
	(void)tc956x_msigen_mask(data, true);
}

static void tc956x_msigen_disable(irq_data *data)
{
	(void)tc956x_msigen_mask(data, false);
}

static int tc956x_msigen_type(irq_data *data, irq_type type)
{
	(void)data;
	return type == IRQ_TYPE_LEVEL_HIGH ? 0 : ENOTSUP;
}

static int tc956x_msigen_map(irq_domain *domain, irq_data *data)
{
	struct tc956x_msigen *msigen = domain->host_data;
	uintn_t flags = spinlock_lock_irqsave(&msigen->lock);
	int r = 0;

	if (msigen->closing)
		r = EBUSY;
	else if (!(MSI_SOURCES & BIT(data->hwirq)))
		r = EINVAL;
	else if (data->type != IRQ_TYPE_NONE && data->type != IRQ_TYPE_LEVEL_HIGH)
		r = EINVAL;
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	return r;
}

static const irq_domain_ops tc956x_msigen_ops = {.map = tc956x_msigen_map};

static bool tc956x_msigen_handler(unsigned int irq, void *context)
{
	struct tc956x_msigen *msigen = context;
	uint32_t pending;
	uintn_t flags;
	int r;

	(void)irq;
	flags = spinlock_lock_irqsave(&msigen->lock);
	if (msigen->closing) {
		spinlock_unlock_irqrestore(&msigen->lock, flags);
		return true;
	}
	r = tc956x_msigen_wait(msigen, MSI_IRQ_POLLS);
	if (r) {
		__atomic_store_n(&msigen->error, r, __ATOMIC_RELEASE);
		spinlock_unlock_irqrestore(&msigen->lock, flags);
		(void)irq_domain_close(msigen->domain);
		irq_disable(msigen->parent_irq);
		return true;
	}
	pending = mmio_read32(msigen->base + MSI_INT_STS) &
		mmio_read32(msigen->base + MSI_OUT_EN) & MSI_SOURCES;
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
		if (!(pending & BIT(source)))
			continue;
		if (!irq_dispatch_domain(msigen->domain, source, 0)) {
			r = irq_set_enabled_checked(msigen->irq[source], false);
			if (r)
				break;
		}
	}
	if (r) {
		__atomic_store_n(&msigen->error, r, __ATOMIC_RELEASE);
		return true;
	}
	flags = spinlock_lock_irqsave(&msigen->lock);
	r = tc956x_msigen_wait(msigen, MSI_IRQ_POLLS);
	if (!r && !msigen->closing) {
		/* A remaining level regenerates this vector after its ACK. */
		mmio_write32(msigen->base + MSI_MASK_CLR, BIT(0));
		(void)mmio_read32(msigen->base + MSI_OUT_EN);
	}
	if (r)
		__atomic_store_n(&msigen->error, r, __ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	if (r) {
		(void)irq_domain_close(msigen->domain);
		irq_disable(msigen->parent_irq);
	}
	/* Vector zero also carries endpoint events with no MSIGEN source. */
	return true;
}

static int tc956x_msigen_quiesce(void *context)
{
	struct tc956x_msigen *msigen = context;
	uintn_t flags;
	int r;

	r = tc956x_msigen_wait(msigen, MSI_STOP_POLLS);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&msigen->lock);
	r = tc956x_msigen_wait(msigen, MSI_IRQ_POLLS);
	if (r)
		goto out;
	mmio_write32(msigen->base + MSI_OUT_EN, 0);
	if (mmio_read32(msigen->base + MSI_OUT_EN))
		r = EIO;
	else
		mmio_write32(msigen->base + MSI_MASK_SET, UINT32_MAX);
out:
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	return r;
}

int tc956x_msigen_initialize(struct tc956x_function *function)
{
	struct tc956x_msigen *msigen = &function->msigen;
	struct tc956x_resources *resources = &function->resources;
	uint32_t offset = resources->msigen_offset;
	int r;

	if (offset > resources->sfr_size || MSI_WINDOW > resources->sfr_size - offset ||
	    resources->msigen_nvec != 1)
		return EINVAL;
	spinlock_init(&msigen->lock);
	msigen->base = function->sfr_base + offset;
	msigen->parent_irq = resources->msigen_irq;
	msigen->chip = (irq_chip) {
		.name = "tc956x-msigen",
		.enable = tc956x_msigen_enable,
		.disable = tc956x_msigen_disable,
		.set_enabled_checked = tc956x_msigen_mask,
		.set_type = tc956x_msigen_type,
	};
	r = tc956x_msigen_quiesce(msigen);
	if (r)
		return r;
	/* All valid sources use the checked single-vector MSI allocation. */
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source += 4) {
		uint32_t mask = 0;
		uint32_t reg = MSI_ROUTE + source;
		uint32_t value;

		for (unsigned int lane = 0; lane < 4 && source + lane < TC956X_IRQ_COUNT; lane++)
			if (MSI_SOURCES & BIT(source + lane))
				mask |= 0x1fU << (lane * 8);
		value = mmio_read32(msigen->base + reg) & ~mask;

		mmio_write32(msigen->base + reg, value);
		if (mmio_read32(msigen->base + reg) & mask)
			return EIO;
	}
	msigen->domain = irq_domain_create_cascade("tc956x-msigen", TC956X_IRQ_COUNT,
						 &msigen->chip, &tc956x_msigen_ops,
						 msigen, msigen->parent_irq);
	if (!msigen->domain)
		return errno ? errno : ENOMEM;
	resources->msigen_domain = msigen->domain;
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
		if (!(MSI_SOURCES & BIT(source)))
			continue;
		r = irq_domain_create_mapping(msigen->domain, source, IRQ_TYPE_LEVEL_HIGH,
					      &msigen->irq[source]);
		if (r)
			return r;
		msigen->mapped |= BIT(source);
	}
	r = irq_register(msigen->parent_irq, tc956x_msigen_handler, msigen, "tc956x-msigen");
	if (r)
		return r;
	msigen->action = true;
	mmio_write32(msigen->base + MSI_MASK_SET, ~(uint32_t)BIT(0));
	mmio_write32(msigen->base + MSI_MASK_CLR, BIT(0));
	(void)mmio_read32(msigen->base + MSI_OUT_EN);
	irq_enable(msigen->parent_irq);
	return 0;
}

int tc956x_msigen_remove(struct tc956x_function *function)
{
	struct tc956x_msigen *msigen = &function->msigen;
	uintn_t flags;
	int r;

	if (!msigen->base)
		return 0;
	flags = spinlock_lock_irqsave(&msigen->lock);
	msigen->closing = true;
	spinlock_unlock_irqrestore(&msigen->lock, flags);
	if (msigen->domain) {
		r = irq_domain_close(msigen->domain);
		if (r)
			return r;
	}
	r = tc956x_msigen_quiesce(msigen);
	if (r)
		return r;
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
		irq_data *data;

		if (!(msigen->mapped & BIT(source)))
			continue;
		data = irq_get_data(msigen->irq[source]);
		if (!data || data->domain != msigen->domain || data->hwirq != source)
			return EIO;
		r = irq_domain_dispose_mapping_checked(msigen->irq[source],
						       tc956x_msigen_quiesce, msigen);
		if (r)
			return r;
		msigen->mapped &= ~BIT(source);
	}
	if (msigen->action) {
		r = irq_unregister_handler(msigen->parent_irq, tc956x_msigen_handler, msigen);
		if (r)
			return r;
		msigen->action = false;
	}
	if (msigen->domain) {
		r = irq_domain_remove(msigen->domain);
		if (r)
			return r;
		msigen->domain = NULL;
		function->resources.msigen_domain = NULL;
	}
	return 0;
}
