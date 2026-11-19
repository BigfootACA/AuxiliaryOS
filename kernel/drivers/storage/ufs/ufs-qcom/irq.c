// SPDX-License-Identifier: GPL-2.0
#include "ufs-qcom.h"
#include <kernel/core/irq.h>

/*
 * Command completion stays polled: the queue state machine owns the UTRD and
 * the CQE until it consumes them. The handler accounts for controller events
 * and acknowledges them so a shared line cannot storm.
 */
static bool qcom_ufs_irq(unsigned int irq, void *arg)
{
	qcom_ufs *q = arg;
	uint32_t status;
	uintn_t flags;

	if (unlikely(!q || !q->base || irq != q->irq))
		return false;
	status = qcom_ufs_read(q, UFS_REG_INTERRUPT_STATUS);
	if (!status)
		return false;
	q->irq_status = status;
	if ((status & (UFS_INT_MCQ_CQ_EVENT | UFS_INT_MCQ_IAG_EVENT)) &&
	    q->mcq_enabled && q->mcq_regions[QCOM_UFS_MCQ_CQD].base) {
		flags = spinlock_lock_irqsave(&q->mcq_lock);
		q->irq_completions++;
		if (!q->mcq_inflight)
			q->irq_esi = qcom_ufs_mcq_read(q, QCOM_UFS_MCQ_CQD,
						       sizeof(uint32_t));
		spinlock_unlock_irqrestore(&q->mcq_lock, flags);
	}
	if (status & (UFS_INT_FATAL_MASK | UFS_INT_UIC_LINK_LOST |
		      UFS_INT_UIC_ERROR)) {
		if (qcom_ufs_check_errors(q, status, false)) {
			q->irq_errors++;
			dev_error(q->dev, "UFS error interrupt %#x", status);
		}
	}
	qcom_ufs_write(q, UFS_REG_INTERRUPT_STATUS, status);
	return true;
}

int qcom_ufs_irq_register(qcom_ufs *q, unsigned int irq)
{
	int r;

	if (unlikely(!q || !q->base || irq == IRQ_SPURIOUS))
		return EINVAL;
	if (q->irq_registered)
		return EBUSY;
	q->irq = irq;
	if ((r = irq_register(irq, qcom_ufs_irq, q, "ufs-qcom")) != 0) {
		q->irq = 0;
		return r;
	}
	q->irq_registered = true;
	qcom_ufs_write(q, UFS_REG_INTERRUPT_STATUS, UINT32_MAX);
	qcom_ufs_irq_update_mask(q);
	irq_enable(irq);
	return 0;
}

/*
 * Reconfiguration may clear INTERRUPT_ENABLE; restore the mask only while a
 * handler owns the line so a polled controller stays masked.
 */
void qcom_ufs_irq_update_mask(qcom_ufs *q)
{
	if (!q || !q->base)
		return;
	qcom_ufs_write(q, UFS_REG_INTERRUPT_ENABLE,
		       q->irq_registered ? QCOM_UFS_IRQ_MASK : 0);
}

void qcom_ufs_irq_release(qcom_ufs *q)
{
	if (!q || !q->irq_registered)
		return;
	irq_disable(q->irq);
	if (q->base)
		qcom_ufs_write(q, UFS_REG_INTERRUPT_ENABLE, 0);
	irq_unregister_handler(q->irq, qcom_ufs_irq, q);
	q->irq_registered = false;
	q->irq = 0;
}

int qcom_ufs_irq_init(qcom_ufs *q)
{
	unsigned int irq = IRQ_SPURIOUS;
	irq_type type = IRQ_TYPE_NONE;
	int r;

	if (unlikely(!q || !q->dev))
		return EINVAL;
	r = of_irq_get(&q->dev->of, 0, &irq, &type);
	if (r) {
		/* A controller described without an interrupt stays polled. */
		dev_verb(q->dev, "no UFS interrupt described: %s", strerror(r));
		return r == -FDT_ERR_NOTFOUND || r == ENOENT ? 0 : r;
	}
	r = qcom_ufs_irq_register(q, irq);
	if (!r && type != IRQ_TYPE_NONE)
		(void)irq_set_type(irq, type);
	return r;
}
