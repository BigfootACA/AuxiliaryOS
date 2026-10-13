#include "bcmgenet-private.h"

static int bcmgenet_remove(device*device){
	bcmgenet_priv*p=device?device->data:NULL;
	net_device*netdev;
	uintn_t flags;
	int first=0,r;
	if(unlikely(!p))return EINVAL;
	netdev=p->netdev;
	if(netdev&&netdev->registered&&(r=netdev_unregister(netdev))!=0&&r!=ENOENT)first=r;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	p->running=false;
	p->worker_stopping=true;
	p->rx_pending=p->tx_pending=false;
	wait_queue_wake_all(&p->event_wait);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	bcmgenet_wait_rx_idle(p);
	if(p->worker){
		if((r=task_join(p->worker,NULL))!=0)return r;
		p->worker=NULL;
	}
	if(p->irq1_registered){
		if((r=irq_unregister_handler(p->irq1,bcmgenet_irq1,p))!=0&&r!=ENOENT)return r;
		p->irq1_registered=false;
	}
	if(p->irq0_registered){
		if((r=irq_unregister_handler(p->irq0,bcmgenet_irq0,p))!=0&&r!=ENOENT)return r;
		p->irq0_registered=false;
	}
	if(p->phydev){
		phy_disconnect(p->phydev);
		phy_device_put(p->phydev);
		p->phydev=NULL;
	}
	if((r=bcmgenet_mdio_unregister(p))!=0)return r;
	bcmgenet_free_buffers(p);
	clk_put(p->clock);
	p->clock=NULL;
	if(netdev)netdev_put(netdev);
	p->netdev=NULL;
	return first;
}

static of_match bcmgenet_of_match[]={
	{.compatible="brcm,genet-v1",.data=&bcmgenet_v1_data},
	{.compatible="brcm,genet-v2",.data=&bcmgenet_v2_data},
	{.compatible="brcm,genet-v3",.data=&bcmgenet_v3_data},
	{.compatible="brcm,genet-v4",.data=&bcmgenet_v4_data},
	{.compatible="brcm,genet-v5",.data=&bcmgenet_v5_data},
	{.compatible="brcm,bcm2711-genet-v5",.data=&bcm2711_data},
	{.compatible="brcm,bcm7712-genet-v5",.data=&bcm7712_data},
	{NULL,NULL},
};

static driver bcmgenet_driver={
	.id="bcmgenet",
	.name="Broadcom GENET Ethernet controller",
	.type=DRIVER_NET,
	.data_size=sizeof(bcmgenet_priv),
	.probe=bcmgenet_probe,
	.remove=bcmgenet_remove,
	.of=bcmgenet_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
INITDATA(driver_bcmgenet_driver,INITDATA_DRIVER,&bcmgenet_driver);
