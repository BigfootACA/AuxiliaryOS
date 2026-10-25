/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include"snoc.h"

typedef struct ath10k_snoc_dev{
	ath10k_snoc snoc;
}ath10k_snoc_dev;

static int ath10k_snoc_probe(device*dev){
	ath10k_snoc_dev*priv;
	int r;
	if(!(priv=zalloc(sizeof(*priv))))return ENOMEM;
	if((r=ath10k_snoc_init(&priv->snoc,dev,QRTR_NODE_BCAST,1))){free(priv);return r;}
	dev->data=priv;
	log_info("%s: ath10k SNOC transport ready",dev->id);
	return 0;
}

static int ath10k_snoc_remove(device*dev){
	ath10k_snoc_dev*priv=dev?dev->data:NULL;
	if(!priv)return 0;
	ath10k_snoc_deinit(&priv->snoc);
	free(priv);
	dev->data=NULL;
	return 0;
}

static const of_match ath10k_snoc_matches[]={
	{"qcom,wcn3990-wifi",NULL},
	{"qcom,ath10k-snoc",NULL},
	{NULL,NULL},
};

static driver ath10k_snoc_driver={
	.id="ath10k-snoc",.name="ath10k SNOC",.type=DRIVER_NET,
	.of=(void*)ath10k_snoc_matches,.probe=ath10k_snoc_probe,.remove=ath10k_snoc_remove,
	.features={.irq=1},
};

REGISTER_DRIVER(ath10k_snoc_driver);
