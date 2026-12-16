/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC command queue engine glue. */

#include "sdhci-msm.h"

#define QCOM_SDCC_CQE_HALT_TIMEOUT_MS 500U
#define QCOM_SDCC_CQE_CLEAR_TIMEOUT_MS 20U

void qcom_cqe_write32(qcom_sdhci*sdhci,unsigned offset,uint32_t value){
	if(!sdhci||!sdhci->cqe_base||offset>sdhci->cqe_length||
	   sdhci->cqe_length-offset<sizeof(uint32_t))return;
	mmio_write32(sdhci->cqe_base+offset,value);
}

uint32_t qcom_cqe_read32(qcom_sdhci*sdhci,unsigned offset){
	if(!sdhci||!sdhci->cqe_base||offset>sdhci->cqe_length||
	   sdhci->cqe_length-offset<sizeof(uint32_t))return 0;
	return mmio_read32(sdhci->cqe_base+offset);
}

static void qcom_sdhci_cqe_set_desc(qcom_sdhci *sdhci,bool halted)
{
	if(!sdhci->adma64)return;
	/* Qualcomm SDHC only accepts 16-byte entries while CQE is halted. */
	if(halted)sdhci->descriptor_size=16;
}

int qcom_sdhci_cqe_init(qcom_sdhci *sdhci)
{
	cqhci_config config;
	uint32_t cfg;
	int r;
	if(unlikely(!sdhci||!sdhci->cqe_base))return EINVAL;
	if(sdhci->cqe_initialized)return 0;
	config=(cqhci_config){
		.slots=CQHCI_MAX_SLOTS,
		.depth=CQHCI_MAX_SLOTS-1U,
		.max_segs=1U,
		.dma64=sdhci->adma64,
		.short_trans_desc=false,
	};
	r=cqhci_init(&sdhci->cqe,sdhci->dev,sdhci->cqe_base,
		     sdhci->cqe_length,&config,&sdhci->cqe_ops);
	if(r)return r;
	cfg=cqhci_readl(&sdhci->cqe,CQHCI_VENDOR_CFG1);
	cqhci_writel(&sdhci->cqe,cfg|CQHCI_VENDOR_DIS_RST_ON_CQ_EN,
		     CQHCI_VENDOR_CFG1);
	sdhci->cqe_initialized=true;
	sdhci->cqe_halted=false;
	/* Card initialisation still uses the 12-byte legacy ADMA entries. */
	if(sdhci->adma64)sdhci->descriptor_size=12;
	sdhci->host.caps|=MMC_CAP_MMC_CMDQ;
	return 0;
}

int qcom_sdhci_cqe_probe(device *dev,qcom_sdhci *sdhci)
{
	if(unlikely(!dev||!sdhci))return EINVAL;
	if(!qcom_sdhci_dt_bool(dev,"supports-cqe"))return ENOTSUP;
	if(!sdhci->cqe_base||!sdhci->adma)return ENOTSUP;
	return qcom_sdhci_cqe_init(sdhci);
}

int qcom_sdhci_cqe_enable(qcom_sdhci *sdhci)
{
	int r;
	if(unlikely(!sdhci||!sdhci->cqe_initialized))return EINVAL;
	if(!sdhci->cqe.enabled)
		r=cqhci_enable(&sdhci->cqe,true);
	else
		r=cqhci_unhalt(&sdhci->cqe);
	if(r)return r;
	sdhci->cqe_halted=false;
	return 0;
}

void qcom_sdhci_cqe_halt(qcom_sdhci *sdhci)
{
	if(!sdhci||!sdhci->cqe_initialized)return;
	if(cqhci_halt(&sdhci->cqe,QCOM_SDCC_CQE_HALT_TIMEOUT_MS))return;
	sdhci->cqe_halted=true;
	qcom_sdhci_cqe_set_desc(sdhci,true);
}

int qcom_sdhci_cqe_recover(qcom_sdhci *sdhci)
{
	int r;
	if(unlikely(!sdhci||!sdhci->cqe_initialized))return EINVAL;
	r=cqhci_recover(&sdhci->cqe,QCOM_SDCC_CQE_HALT_TIMEOUT_MS,
			QCOM_SDCC_CQE_CLEAR_TIMEOUT_MS);
	if(r)return r;
	sdhci->cqe_halted=true;
	qcom_sdhci_cqe_set_desc(sdhci,true);
	return 0;
}

int qcom_sdhci_cqe_irq(qcom_sdhci *sdhci,uint32_t status)
{
	bool cmd_error,data_error;
	int r;
	if(unlikely(!sdhci||!sdhci->cqe_initialized))return EINVAL;
	if(!sdhci->cqe.enabled)return 0;
	cmd_error=!!(status&(SDHCI_INT_TIMEOUT|SDHCI_INT_CRC|
			     SDHCI_INT_END_BIT|SDHCI_INT_INDEX));
	data_error=!!(status&(SDHCI_INT_DATA_TIMEOUT|SDHCI_INT_DATA_CRC|
			       SDHCI_INT_DATA_END_BIT|SDHCI_INT_ADMA_ERROR|
			       SDHCI_INT_BUS_POWER));
	r=cqhci_irq(&sdhci->cqe,cmd_error,data_error);
	if(r<0)qcom_sdhci_cqe_halt(sdhci);
	return r;
}

void qcom_sdhci_cqe_free(qcom_sdhci *sdhci)
{
	if(!sdhci||!sdhci->cqe_initialized)return;
	cqhci_release(&sdhci->cqe);
	sdhci->cqe_initialized=false;
	sdhci->cqe_halted=false;
	sdhci->host.caps&=~MMC_CAP_MMC_CMDQ;
}

int qcom_sdhci_cqe_quiesce(qcom_sdhci *sdhci)
{
	if(!sdhci||!sdhci->cqe_initialized)return 0;
	if(sdhci->cqe.qcnt)return EBUSY;
	if(sdhci->cqe.enabled&&!sdhci->cqe.halted){
		if(cqhci_halt(&sdhci->cqe,QCOM_SDCC_CQE_HALT_TIMEOUT_MS))
			return EBUSY;
	}
	return 0;
}

int qcom_sdhci_cqe_release(qcom_sdhci *sdhci)
{
	int r=qcom_sdhci_cqe_quiesce(sdhci);
	if(r)return r;
	qcom_sdhci_cqe_free(sdhci);
	return 0;
}
