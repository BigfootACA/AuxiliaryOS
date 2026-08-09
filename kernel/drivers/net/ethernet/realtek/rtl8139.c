/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-8129/8139 PCI Fast Ethernet driver. */

#define TAG "rtl8139"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<kernel/dma.h>
#include<kernel/ethernet.h>
#include<kernel/irq.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/netdevice.h>
#include<kernel/pci.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/sync.h>
#include<kernel/task.h>
#include<platform.h>

#define RTL8139_VENDOR_REALTEK 0x10ec
#define RTL8139_RX_RING_SIZE   (32U*1024U)
#define RTL8139_RX_PAD         16U
#define RTL8139_RX_WRAP_PAD    2048U
#define RTL8139_RX_ALLOC_SIZE  (RTL8139_RX_RING_SIZE+RTL8139_RX_PAD+RTL8139_RX_WRAP_PAD)
#define RTL8139_TX_SLOTS       4U
#define RTL8139_TX_BUFFER_SIZE 1792U
#define RTL8139_TX_ALLOC_SIZE  (RTL8139_TX_SLOTS*RTL8139_TX_BUFFER_SIZE)
#define RTL8139_RX_BUDGET      64U
#define RTL8139_ETH_HLEN       14U
#define RTL8139_MIN_MTU        68U
#define RTL8139_MAX_MTU        1500U
#define RTL8139_MMIO_MIN       0x80U

enum rtl8139_register{
	RTL8139_MAC0=0x00,
	RTL8139_MAR0=0x08,
	RTL8139_TX_STATUS0=0x10,
	RTL8139_TX_ADDR0=0x20,
	RTL8139_RX_BUF=0x30,
	RTL8139_CHIP_CMD=0x37,
	RTL8139_RX_BUF_PTR=0x38,
	RTL8139_INTR_MASK=0x3c,
	RTL8139_INTR_STATUS=0x3e,
	RTL8139_TX_CONFIG=0x40,
	RTL8139_RX_CONFIG=0x44,
	RTL8139_RX_MISSED=0x4c,
	RTL8139_CFG9346=0x50,
	RTL8139_CONFIG1=0x52,
	RTL8139_HLT_CLK=0x5b,
	RTL8139_MULTI_INTR=0x5c,
	RTL8139_BM_STATUS=0x64,
};

#define RTL8139_CMD_RESET       0x10U
#define RTL8139_CMD_RX_ENABLE   0x08U
#define RTL8139_CMD_TX_ENABLE   0x04U
#define RTL8139_CMD_RX_EMPTY    0x01U

#define RTL8139_INT_PCI_ERROR   0x8000U
#define RTL8139_INT_PCS_TIMEOUT 0x4000U
#define RTL8139_INT_RX_FIFO     0x0040U
#define RTL8139_INT_LINK        0x0020U
#define RTL8139_INT_RX_OVERFLOW 0x0010U
#define RTL8139_INT_TX_ERROR    0x0008U
#define RTL8139_INT_TX_OK       0x0004U
#define RTL8139_INT_RX_ERROR    0x0002U
#define RTL8139_INT_RX_OK       0x0001U
#define RTL8139_INT_RX (RTL8139_INT_RX_FIFO|RTL8139_INT_RX_OVERFLOW|RTL8139_INT_RX_OK)
#define RTL8139_INT_TX (RTL8139_INT_TX_ERROR|RTL8139_INT_TX_OK)
#define RTL8139_INT_ERROR (RTL8139_INT_PCI_ERROR|RTL8139_INT_PCS_TIMEOUT|RTL8139_INT_RX_ERROR)
#define RTL8139_INT_MASK (RTL8139_INT_PCI_ERROR|RTL8139_INT_PCS_TIMEOUT|\
	RTL8139_INT_RX_FIFO|RTL8139_INT_LINK|RTL8139_INT_RX_OVERFLOW|\
	RTL8139_INT_TX_ERROR|RTL8139_INT_TX_OK|RTL8139_INT_RX_ERROR|\
	RTL8139_INT_RX_OK)

#define RTL8139_TX_HOST_OWNS  0x00002000U
#define RTL8139_TX_UNDERRUN   0x00004000U
#define RTL8139_TX_OK         0x00008000U
#define RTL8139_TX_WINDOW     0x20000000U
#define RTL8139_TX_ABORTED    0x40000000U
#define RTL8139_TX_COMPLETE (RTL8139_TX_OK|RTL8139_TX_UNDERRUN|RTL8139_TX_ABORTED)

#define RTL8139_RX_OK          0x0001U
#define RTL8139_RX_ERROR_BITS  0x003eU
#define RTL8139_RX_ACCEPT_ALL  0x01U
#define RTL8139_RX_ACCEPT_PHYS 0x02U
#define RTL8139_RX_ACCEPT_MCAST 0x04U
#define RTL8139_RX_ACCEPT_BCAST 0x08U
#define RTL8139_RX_NO_WRAP     0x0080U
#define RTL8139_RX_32K         0x1000U
#define RTL8139_RX_FIFO_NONE   (7U<<13)
#define RTL8139_RX_DMA_BURST   (7U<<8)
#define RTL8139_TX_DMA_BURST   (6U<<8)
#define RTL8139_TX_RETRY       (8U<<4)
#define RTL8139_TX_IFG96       (3U<<24)
#define RTL8139_TX_FIFO        (256U<<11)
#define RTL8139_CFG_UNLOCK     0xc0U
#define RTL8139_LINK_STATUS    0x0004U

typedef struct rtl8139_private{
	pci_dev*pdev;
	device*dma_dev;
	net_device*netdev;
	void*mmio;
	uint64_t mmio_size;
	unsigned bar;
	int irq;
	spinlock lock;
	wait_queue worker_wait;
	task*worker;
	uint8_t*rx_ring;
	dma_addr_t rx_dma;
	uint8_t*tx_buffers;
	dma_addr_t tx_dma;
	uint32_t cur_rx;
	uint32_t tx_next,tx_clean,tx_used;
	uint32_t tx_threshold;
	uint16_t pending;
	unsigned irq_active;
	bool running;
	bool removing;
	bool worker_stopping;
	bool irq_registered;
	bool vectors_allocated;
	bool link_up;
}rtl8139_private;

static inline uint8_t rtl8139_read8(rtl8139_private*p,unsigned reg){
	return mmio_read8(p->mmio+reg);
}
static inline uint16_t rtl8139_read16(rtl8139_private*p,unsigned reg){
	return mmio_read16(p->mmio+reg);
}
static inline uint32_t rtl8139_read32(rtl8139_private*p,unsigned reg){
	return mmio_read32(p->mmio+reg);
}
static inline void rtl8139_write8(rtl8139_private*p,unsigned reg,uint8_t val){
	mmio_write8(p->mmio+reg,val);
}
static inline void rtl8139_write16(rtl8139_private*p,unsigned reg,uint16_t val){
	mmio_write16(p->mmio+reg,val);
}
static inline void rtl8139_write32(rtl8139_private*p,unsigned reg,uint32_t val){
	mmio_write32(p->mmio+reg,val);
}
static inline void rtl8139_flush(rtl8139_private*p){
	(void)rtl8139_read8(p,RTL8139_CHIP_CMD);
}

static void rtl8139_stat_error(rtl8139_private*p,bool receive){
	spinlock_lock(&p->netdev->lock);
	if(receive)p->netdev->stats.rx_errors++;
	else p->netdev->stats.tx_errors++;
	spinlock_unlock(&p->netdev->lock);
}

static int rtl8139_reset(rtl8139_private*p){
	rtl8139_write8(p,RTL8139_CHIP_CMD,RTL8139_CMD_RESET);
	for(unsigned i=0;i<1000;i++){
		if(!(rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RESET))return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static void rtl8139_program_mac(rtl8139_private*p,const uint8_t*mac){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint16_t high=(uint16_t)mac[4]|((uint16_t)mac[5]<<8);
	rtl8139_write8(p,RTL8139_CFG9346,RTL8139_CFG_UNLOCK);
	rtl8139_write32(p,RTL8139_MAC0,low);
	rtl8139_write16(p,RTL8139_MAC0+4,high);
	rtl8139_write8(p,RTL8139_CFG9346,0);
	rtl8139_flush(p);
}

static void rtl8139_free_buffers(rtl8139_private*p){
	if(p->tx_buffers)dma_free_coherent(p->dma_dev,RTL8139_TX_ALLOC_SIZE,
		p->tx_buffers,p->tx_dma);
	if(p->rx_ring)dma_free_coherent(p->dma_dev,RTL8139_RX_ALLOC_SIZE,
		p->rx_ring,p->rx_dma);
	p->tx_buffers=NULL,p->rx_ring=NULL,p->tx_dma=p->rx_dma=0;
}

static int rtl8139_alloc_buffers(rtl8139_private*p){
	p->rx_ring=dma_alloc_coherent(p->dma_dev,RTL8139_RX_ALLOC_SIZE,&p->rx_dma);
	p->tx_buffers=dma_alloc_coherent(p->dma_dev,RTL8139_TX_ALLOC_SIZE,&p->tx_dma);
	if(!p->rx_ring||!p->tx_buffers){rtl8139_free_buffers(p);RET(ENOMEM);}
	if((p->rx_dma>>32)||(p->tx_dma>>32)||
	   ((p->tx_dma+RTL8139_TX_ALLOC_SIZE-1)>>32)){
		rtl8139_free_buffers(p);
		RET(ERANGE);
	}
	memzero(p->rx_ring,RTL8139_RX_ALLOC_SIZE);
	memzero(p->tx_buffers,RTL8139_TX_ALLOC_SIZE);
	dma_sync_single_for_device(p->dma_dev,p->rx_dma,RTL8139_RX_ALLOC_SIZE,
		DMA_FROM_DEVICE);
	dma_sync_single_for_device(p->dma_dev,p->tx_dma,RTL8139_TX_ALLOC_SIZE,
		DMA_TO_DEVICE);
	return 0;
}

static uint32_t rtl8139_rx_mode(rtl8139_private*p,uint32_t flags){
	uint32_t value=RTL8139_RX_FIFO_NONE|RTL8139_RX_DMA_BURST|
		RTL8139_RX_32K|RTL8139_RX_NO_WRAP|RTL8139_RX_ACCEPT_PHYS|
		RTL8139_RX_ACCEPT_BCAST;
	(void)p;
	if(flags&NETDEV_F_PROMISC)value|=RTL8139_RX_ACCEPT_ALL|
		RTL8139_RX_ACCEPT_MCAST;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))
		value|=RTL8139_RX_ACCEPT_MCAST;
	return value;
}

static int rtl8139_hw_start(rtl8139_private*p){
	int r=rtl8139_reset(p);
	if(r)return r;
	rtl8139_program_mac(p,p->netdev->dev_addr);
	p->cur_rx=p->tx_next=p->tx_clean=p->tx_used=0;
	p->tx_threshold=RTL8139_TX_FIFO;
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write16(p,RTL8139_INTR_STATUS,UINT16_MAX);
	rtl8139_write32(p,RTL8139_RX_BUF,(uint32_t)p->rx_dma);
	rtl8139_write8(p,RTL8139_CHIP_CMD,
		RTL8139_CMD_RX_ENABLE|RTL8139_CMD_TX_ENABLE);
	rtl8139_write32(p,RTL8139_RX_CONFIG,
		rtl8139_rx_mode(p,p->netdev->flags));
	rtl8139_write32(p,RTL8139_TX_CONFIG,
		RTL8139_TX_IFG96|RTL8139_TX_DMA_BURST|RTL8139_TX_RETRY);
	rtl8139_write32(p,RTL8139_MAR0,UINT32_MAX);
	rtl8139_write32(p,RTL8139_MAR0+4,UINT32_MAX);
	for(unsigned i=0;i<RTL8139_TX_SLOTS;i++)
		rtl8139_write32(p,RTL8139_TX_ADDR0+i*4,
			(uint32_t)(p->tx_dma+i*RTL8139_TX_BUFFER_SIZE));
	rtl8139_write32(p,RTL8139_RX_MISSED,0);
	rtl8139_write16(p,RTL8139_MULTI_INTR,
		rtl8139_read16(p,RTL8139_MULTI_INTR)&0x0fffU);
	rtl8139_flush(p);
	return 0;
}

static void rtl8139_tx_reclaim_locked(rtl8139_private*p){
	while(p->tx_used){
		unsigned index=p->tx_clean;
		uint32_t status=rtl8139_read32(p,RTL8139_TX_STATUS0+index*4);
		if(!(status&RTL8139_TX_COMPLETE))break;
		if(status&(RTL8139_TX_ABORTED|RTL8139_TX_WINDOW)){
			rtl8139_stat_error(p,false);
			if(status&RTL8139_TX_ABORTED)
				rtl8139_write32(p,RTL8139_TX_CONFIG,
					rtl8139_read32(p,RTL8139_TX_CONFIG)|1U);
		}else if(status&RTL8139_TX_UNDERRUN){
			if(p->tx_threshold<0x00300000U)p->tx_threshold+=0x00020000U;
		}
		p->tx_clean=(index+1)%RTL8139_TX_SLOTS;
		p->tx_used--;
	}
}

static bool rtl8139_rx_process(rtl8139_private*p){
	unsigned count=0;
	while(count++<RTL8139_RX_BUDGET){
		uint32_t offset,status_word;
		uint16_t status,length;
		uint8_t*packet;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)||
		   (rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RX_EMPTY)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		offset=p->cur_rx%RTL8139_RX_RING_SIZE;
		dma_sync_single_for_cpu(p->dma_dev,p->rx_dma+offset,
			RTL8139_RX_WRAP_PAD,DMA_FROM_DEVICE);
		memcpy(&status_word,p->rx_ring+offset,sizeof(status_word));
		status=(uint16_t)status_word,length=(uint16_t)(status_word>>16);
		packet=p->rx_ring+offset+4;
		if(length<8||length>p->netdev->mtu+RTL8139_ETH_HLEN+4||
		   !(status&RTL8139_RX_OK)||(status&RTL8139_RX_ERROR_BITS)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			rtl8139_stat_error(p,true);
			flags=spinlock_lock_irqsave(&p->lock);
			if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
				rtl8139_write8(p,RTL8139_CHIP_CMD,RTL8139_CMD_TX_ENABLE);
				rtl8139_write8(p,RTL8139_CHIP_CMD,
					RTL8139_CMD_TX_ENABLE|RTL8139_CMD_RX_ENABLE);
				rtl8139_write32(p,RTL8139_RX_CONFIG,
					rtl8139_rx_mode(p,p->netdev->flags));
				p->cur_rx=0;
			}
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)ethernet_receive(p->netdev,packet,length-4);
		flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		p->cur_rx=(p->cur_rx+length+7U)&~3U;
		rtl8139_write16(p,RTL8139_RX_BUF_PTR,(uint16_t)(p->cur_rx-16U));
		dma_sync_single_for_device(p->dma_dev,p->rx_dma+offset,
			RTL8139_RX_WRAP_PAD,DMA_FROM_DEVICE);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return !(rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RX_EMPTY);
}

static void rtl8139_update_link(rtl8139_private*p){
	bool link=!!(rtl8139_read16(p,RTL8139_BM_STATUS)&RTL8139_LINK_STATUS);
	if(link!=p->link_up){
		p->link_up=link;
		log_info("%s: link %s",p->netdev->name,link?"up":"down");
	}
	(void)netdev_set_carrier(p->netdev,link);
}

static int rtl8139_worker(void*arg){
	rtl8139_private*p=arg;
	for(;;){
		uint16_t pending;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(!p->worker_stopping&&!p->pending){
			int r=wait_queue_wait_guarded_irqsave(
				&p->worker_wait,&p->lock,&flags);
			if(r){spinlock_unlock_irqrestore(&p->lock,flags);return r;}
		}
		if(p->worker_stopping){spinlock_unlock_irqrestore(&p->lock,flags);break;}
		pending=p->pending,p->pending=0;
		spinlock_unlock_irqrestore(&p->lock,flags);

		if(pending&RTL8139_INT_TX){
			flags=spinlock_lock_irqsave(&p->lock);
			rtl8139_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if((pending&RTL8139_INT_RX)&&rtl8139_rx_process(p))pending|=RTL8139_INT_RX;
		if(pending&RTL8139_INT_LINK)rtl8139_update_link(p);
		if(pending&RTL8139_INT_ERROR)rtl8139_stat_error(p,true);

		flags=spinlock_lock_irqsave(&p->lock);
		if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			uint16_t status=rtl8139_read16(p,RTL8139_INTR_STATUS)&RTL8139_INT_MASK;
			if(status){
				rtl8139_write16(p,RTL8139_INTR_STATUS,status);
				p->pending|=status;
			}
			if(pending&RTL8139_INT_RX)p->pending|=RTL8139_INT_RX;
			if(!p->pending)rtl8139_write16(p,RTL8139_INTR_MASK,RTL8139_INT_MASK);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

static bool rtl8139_interrupt(unsigned irq,void*arg){
	rtl8139_private*p=arg;
	uint16_t status;
	bool running;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE);
	if(!running){__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);return false;}
	status=rtl8139_read16(p,RTL8139_INTR_STATUS)&RTL8139_INT_MASK;
	if(!status||status==UINT16_MAX){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write16(p,RTL8139_INTR_STATUS,status);
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->pending|=status;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

static rtl8139_private*rtl8139_from_netdev(net_device*dev){
	return dev?*(rtl8139_private**)netdev_priv(dev):NULL;
}

static int rtl8139_open(net_device*dev){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	int r;
	if(unlikely(!p))RET(ENODEV);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	if((r=rtl8139_alloc_buffers(p))!=0)return r;
	if((r=rtl8139_hw_start(p))!=0)goto buffers;
	p->pending=0,p->worker_stopping=false;
	if(!(p->worker=task_create_kernel_ex(
		"rtl8139-rx",rtl8139_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;goto hardware;
	}
	if((r=task_start(p->worker))!=0){task_free(p->worker);p->worker=NULL;goto hardware;}
	if((r=irq_register(p->irq,rtl8139_interrupt,p,"rtl8139"))!=0)goto worker;
	p->irq_registered=true;
	__atomic_store_n(&p->running,true,__ATOMIC_RELEASE);
	(void)rtl8139_read16(p,RTL8139_INTR_STATUS);
	irq_enable(p->irq);
	rtl8139_write16(p,RTL8139_INTR_MASK,RTL8139_INT_MASK);
	rtl8139_update_link(p);
	return 0;
worker:
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->worker_stopping=true;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	(void)task_join(p->worker,NULL),p->worker=NULL;
hardware:
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write8(p,RTL8139_CHIP_CMD,0);
buffers:
	rtl8139_free_buffers(p);
	return r;
}

static int rtl8139_stop(net_device*dev){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	if(!p||!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	__atomic_store_n(&p->running,false,__ATOMIC_RELEASE);
	rtl8139_write8(p,RTL8139_CHIP_CMD,0);
	p->worker_stopping=true,p->pending=0;
	wait_queue_wake_all(&p->worker_wait);
	rtl8139_flush(p);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		(void)irq_unregister_handler(p->irq,rtl8139_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker)(void)task_join(p->worker,NULL);
	p->worker=NULL;
	rtl8139_free_buffers(p);
	p->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int rtl8139_start_xmit(net_device*dev,const void*packet,size_t length){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	unsigned index;
	uint8_t*buffer;
	uintn_t flags;
	size_t wire_length=length<60?60:length;
	if(unlikely(!p||!packet||length<RTL8139_ETH_HLEN||
	   length>dev->mtu+RTL8139_ETH_HLEN||
	   length>RTL8139_TX_BUFFER_SIZE))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);RET(ENETDOWN);
	}
	rtl8139_tx_reclaim_locked(p);
	if(p->tx_used>=RTL8139_TX_SLOTS){
		spinlock_unlock_irqrestore(&p->lock,flags);RET(ENOSPC);
	}
	index=p->tx_next,buffer=p->tx_buffers+index*RTL8139_TX_BUFFER_SIZE;
	memzero(buffer,wire_length);
	memcpy(buffer,packet,length);
	dma_sync_single_for_device(p->dma_dev,
		p->tx_dma+index*RTL8139_TX_BUFFER_SIZE,wire_length,DMA_TO_DEVICE);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	rtl8139_write32(p,RTL8139_TX_STATUS0+index*4,
		p->tx_threshold|(uint32_t)wire_length);
	p->tx_next=(index+1)%RTL8139_TX_SLOTS,p->tx_used++;
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int rtl8139_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=RTL8139_MIN_MTU&&mtu<=RTL8139_MAX_MTU?0:EINVAL;
}

static int rtl8139_set_mac(net_device*dev,const void*address,size_t length){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))rtl8139_program_mac(p,address);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int rtl8139_set_rx_mode(net_device*dev,uint32_t mode){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))
		rtl8139_write32(p,RTL8139_RX_CONFIG,rtl8139_rx_mode(p,mode));
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops rtl8139_netdev_ops={
	.open=rtl8139_open,
	.stop=rtl8139_stop,
	.start_xmit=rtl8139_start_xmit,
	.set_mtu=rtl8139_set_mtu,
	.set_mac_address=rtl8139_set_mac,
	.set_rx_mode=rtl8139_set_rx_mode,
};

#define RTL8139_PCI_ID(_vendor,_device) {\
	.vendor=(_vendor),.device=(_device),\
	.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID\
}

static const struct pci_device_id rtl8139_pci_ids[]={
	RTL8139_PCI_ID(RTL8139_VENDOR_REALTEK,0x8139),
	RTL8139_PCI_ID(RTL8139_VENDOR_REALTEK,0x8138),
	RTL8139_PCI_ID(0x1113,0x1211),
	RTL8139_PCI_ID(0x1500,0x1360),
	RTL8139_PCI_ID(0x4033,0x1360),
	RTL8139_PCI_ID(0x1186,0x1300),
	RTL8139_PCI_ID(0x1186,0x1340),
	RTL8139_PCI_ID(0x13d1,0xab06),
	RTL8139_PCI_ID(0x1259,0xa117),
	RTL8139_PCI_ID(0x1259,0xa11e),
	RTL8139_PCI_ID(0x14ea,0xab06),
	RTL8139_PCI_ID(0x14ea,0xab07),
	RTL8139_PCI_ID(0x11db,0x1234),
	RTL8139_PCI_ID(0x1432,0x9130),
	RTL8139_PCI_ID(0x02ac,0x1012),
	RTL8139_PCI_ID(0x018a,0x0106),
	RTL8139_PCI_ID(0x126c,0x1211),
	RTL8139_PCI_ID(0x1743,0x8139),
	RTL8139_PCI_ID(0x021b,0x8139),
	RTL8139_PCI_ID(0x16ec,0xab06),
	{},
};

static int rtl8139_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++){
		if((pdev->resource[i].flags&PCI_RESOURCE_MEM)&&
		   pci_resource_len(pdev,i)>=RTL8139_MMIO_MIN){*bar=i;return 0;}
	}
	RET(ENODEV);
}

static int rtl8139_probe(pci_dev*pdev,const struct pci_device_id*id){
	rtl8139_private*p=NULL;
	net_device*netdev=NULL;
	uint8_t mac[6];
	int count,r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev,p->irq=-1;
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("rtl8139-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if((r=rtl8139_find_bar(pdev,&p->bar))!=0||
	   !(p->mmio=pci_iomap(pdev,p->bar))){r=ENODEV;goto disable;}
	p->mmio_size=pci_resource_len(pdev,p->bar);
	rtl8139_write8(p,RTL8139_HLT_CLK,'R');
	rtl8139_write8(p,RTL8139_CONFIG1,
		rtl8139_read8(p,RTL8139_CONFIG1)&~0x03U);
	if(rtl8139_read32(p,RTL8139_TX_CONFIG)==UINT32_MAX){r=EIO;goto disable;}
	p->dma_dev=pdev->bus&&pdev->bus->domain&&pdev->bus->domain->host?
		pdev->bus->domain->host->dev:NULL;
	for(unsigned i=0;i<6;i++)mac[i]=rtl8139_read8(p,RTL8139_MAC0+i);
	if(!ethernet_address_valid(mac)){r=EADDRNOTAVAIL;goto disable;}
	pci_set_master(pdev);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count?:ENOSPC;goto disable;}
	p->vectors_allocated=true,p->irq=pci_irq_vector(pdev,0);
	if(p->irq<0){r=ENXIO;goto vectors;}
	if(!(netdev=netdev_alloc(sizeof(rtl8139_private*),"eth%d",
		&rtl8139_netdev_ops))){r=ENOMEM;goto vectors;}
	*(rtl8139_private**)netdev_priv(netdev)=p;
	netdev->parent=p->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=RTL8139_MAX_MTU;
	netdev->tx_queue_len=RTL8139_TX_SLOTS;
	p->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0||
	   (r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info("%s: RTL8139 at BAR%u=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,p->bar,p->mmio,p->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
	return 0;
registered:
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(netdev);
netdev:
	p->netdev=NULL;
	netdev_put(netdev);
vectors:
	pci_free_irq_vectors(pdev),p->vectors_allocated=false;
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(p);
	return r;
}

static void rtl8139_remove(pci_dev*pdev){
	rtl8139_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p);
}

static pci_driver rtl8139_driver={
	.name="rtl8139",
	.id_table=rtl8139_pci_ids,
	.probe=rtl8139_probe,
	.remove=rtl8139_remove,
};

REGISTER_PCI_DRIVER(rtl8139_driver);
