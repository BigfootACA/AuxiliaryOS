/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-810x/811x/816x PCI Ethernet driver. */

#define TAG "r8169"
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

#define R8169_VENDOR_REALTEK 0x10ec
#define R8169_TX_RING_SIZE   64U
#define R8169_RX_RING_SIZE   64U
#define R8169_BUFFER_SIZE    2048U
#define R8169_ETH_HLEN       14U
#define R8169_MIN_MTU        68U
#define R8169_MAX_MTU        1500U
#define R8169_RX_BUDGET      64U
#define R8169_MMIO_MIN       0x100U

enum r8169_register{
	R8169_MAC0=0x00,
	R8169_MAC4=0x04,
	R8169_MAR0=0x08,
	R8169_TX_DESC_LOW=0x20,
	R8169_TX_DESC_HIGH=0x24,
	R8169_CHIP_CMD=0x37,
	R8169_TX_POLL=0x38,
	R8169_INTR_MASK=0x3c,
	R8169_INTR_STATUS=0x3e,
	R8169_TX_CONFIG=0x40,
	R8169_RX_CONFIG=0x44,
	R8169_CFG9346=0x50,
	R8169_PHY_STATUS=0x6c,
	R8169_RX_MAX_SIZE=0xda,
	R8169_CPLUS_CMD=0xe0,
	R8169_INTR_MITIGATE=0xe2,
	R8169_RX_DESC_LOW=0xe4,
	R8169_RX_DESC_HIGH=0xe8,
	R8169_TX_THRESHOLD=0xec,
};

#define R8169_CMD_STOP_REQ  0x80U
#define R8169_CMD_RESET     0x10U
#define R8169_CMD_RX_ENABLE 0x08U
#define R8169_CMD_TX_ENABLE 0x04U
#define R8169_TX_POLL_NPQ   0x40U

#define R8169_INT_SYS_ERROR  0x8000U
#define R8169_INT_PCS_TIMEOUT 0x4000U
#define R8169_INT_TX_DESC    0x0080U
#define R8169_INT_RX_FIFO    0x0040U
#define R8169_INT_LINK       0x0020U
#define R8169_INT_RX_OVERFLOW 0x0010U
#define R8169_INT_TX_ERROR   0x0008U
#define R8169_INT_TX_OK      0x0004U
#define R8169_INT_RX_ERROR   0x0002U
#define R8169_INT_RX_OK      0x0001U
#define R8169_INT_RX (R8169_INT_RX_FIFO|R8169_INT_RX_OVERFLOW|\
	R8169_INT_RX_ERROR|R8169_INT_RX_OK)
#define R8169_INT_TX (R8169_INT_TX_DESC|R8169_INT_TX_ERROR|R8169_INT_TX_OK)
#define R8169_INT_ERROR (R8169_INT_SYS_ERROR|R8169_INT_PCS_TIMEOUT)
#define R8169_INT_MASK (R8169_INT_SYS_ERROR|R8169_INT_PCS_TIMEOUT|\
	R8169_INT_TX_DESC|R8169_INT_RX_FIFO|R8169_INT_LINK|\
	R8169_INT_RX_OVERFLOW|R8169_INT_TX_ERROR|R8169_INT_TX_OK|\
	R8169_INT_RX_ERROR|R8169_INT_RX_OK)

#define R8169_DESC_OWN       0x80000000U
#define R8169_DESC_RING_END  0x40000000U
#define R8169_DESC_FIRST     0x20000000U
#define R8169_DESC_LAST      0x10000000U
#define R8169_DESC_RX_ERROR  0x00200000U
#define R8169_DESC_RX_RUNT   0x00100000U
#define R8169_DESC_RX_CRC    0x00080000U
#define R8169_DESC_LENGTH    0x00003fffU

#define R8169_RX_ACCEPT_ALL   0x01U
#define R8169_RX_ACCEPT_PHYS  0x02U
#define R8169_RX_ACCEPT_MCAST 0x04U
#define R8169_RX_ACCEPT_BCAST 0x08U
#define R8169_RX_FIFO_NONE    (7U<<13)
#define R8169_RX_DMA_BURST    (7U<<8)
#define R8169_TX_DMA_BURST    (7U<<8)
#define R8169_TX_IFG96        (3U<<24)
#define R8169_CPLUS_MULTI_RW   0x0008U
#define R8169_CPLUS_DAC        0x0010U
#define R8169_CFG_UNLOCK       0xc0U
#define R8169_PHY_LINK         0x02U
#define R8169_PHY_10           0x04U
#define R8169_PHY_100          0x08U
#define R8169_PHY_1000         0x10U
#define R8169_PHY_FULL         0x01U

typedef struct r8169_desc{
	uint32_t opts1;
	uint32_t opts2;
	uint64_t address;
}r8169_desc;

typedef struct r8169_private{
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
	r8169_desc*rx_desc;
	dma_addr_t rx_desc_dma;
	r8169_desc*tx_desc;
	dma_addr_t tx_desc_dma;
	uint8_t*rx_buffers;
	dma_addr_t rx_buffers_dma;
	uint8_t*tx_buffers;
	dma_addr_t tx_buffers_dma;
	uint32_t rx_next,tx_next,tx_clean,tx_used;
	uint16_t pending;
	unsigned irq_active;
	bool running;
	bool removing;
	bool worker_stopping;
	bool irq_registered;
	bool vectors_allocated;
	bool link_up;
}r8169_private;

static inline uint8_t r8169_read8(r8169_private*p,unsigned reg){
	return mmio_read8(p->mmio+reg);
}
static inline uint16_t r8169_read16(r8169_private*p,unsigned reg){
	return mmio_read16(p->mmio+reg);
}
static inline uint32_t r8169_read32(r8169_private*p,unsigned reg){
	return mmio_read32(p->mmio+reg);
}
static inline void r8169_write8(r8169_private*p,unsigned reg,uint8_t val){
	mmio_write8(p->mmio+reg,val);
}
static inline void r8169_write16(r8169_private*p,unsigned reg,uint16_t val){
	mmio_write16(p->mmio+reg,val);
}
static inline void r8169_write32(r8169_private*p,unsigned reg,uint32_t val){
	mmio_write32(p->mmio+reg,val);
}
static inline void r8169_flush(r8169_private*p){
	(void)r8169_read8(p,R8169_CHIP_CMD);
}

static void r8169_stat_error(r8169_private*p,bool receive){
	spinlock_lock(&p->netdev->lock);
	if(receive)p->netdev->stats.rx_errors++;
	else p->netdev->stats.tx_errors++;
	spinlock_unlock(&p->netdev->lock);
}

static int r8169_reset(r8169_private*p){
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_RESET);
	for(unsigned i=0;i<1000;i++){
		if(!(r8169_read8(p,R8169_CHIP_CMD)&R8169_CMD_RESET))return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static void r8169_program_mac(r8169_private*p,const uint8_t*mac){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint16_t high=(uint16_t)mac[4]|((uint16_t)mac[5]<<8);
	r8169_write8(p,R8169_CFG9346,R8169_CFG_UNLOCK);
	r8169_write32(p,R8169_MAC4,high);
	r8169_flush(p);
	r8169_write32(p,R8169_MAC0,low);
	r8169_flush(p);
	r8169_write8(p,R8169_CFG9346,0);
}

static void r8169_free_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	if(p->tx_buffers)dma_free_coherent(p->dma_dev,tx_buffer_size,
		p->tx_buffers,p->tx_buffers_dma);
	if(p->rx_buffers)dma_free_coherent(p->dma_dev,rx_buffer_size,
		p->rx_buffers,p->rx_buffers_dma);
	if(p->tx_desc)dma_free_coherent(p->dma_dev,tx_desc_size,
		p->tx_desc,p->tx_desc_dma);
	if(p->rx_desc)dma_free_coherent(p->dma_dev,rx_desc_size,
		p->rx_desc,p->rx_desc_dma);
	p->rx_desc=p->tx_desc=NULL,p->rx_buffers=p->tx_buffers=NULL;
	p->rx_desc_dma=p->tx_desc_dma=p->rx_buffers_dma=p->tx_buffers_dma=0;
}

static int r8169_alloc_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	p->rx_desc=dma_alloc_coherent(p->dma_dev,rx_desc_size,&p->rx_desc_dma);
	p->tx_desc=dma_alloc_coherent(p->dma_dev,tx_desc_size,&p->tx_desc_dma);
	p->rx_buffers=dma_alloc_coherent(p->dma_dev,rx_buffer_size,&p->rx_buffers_dma);
	p->tx_buffers=dma_alloc_coherent(p->dma_dev,tx_buffer_size,&p->tx_buffers_dma);
	if(!p->rx_desc||!p->tx_desc||!p->rx_buffers||!p->tx_buffers){
		r8169_free_rings(p);RET(ENOMEM);
	}
	if((p->rx_desc_dma&0xff)||(p->tx_desc_dma&0xff)){
		r8169_free_rings(p);RET(EFAULT);
	}
	return 0;
}

static void r8169_init_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	memzero(p->rx_desc,rx_desc_size),memzero(p->tx_desc,tx_desc_size);
	memzero(p->rx_buffers,rx_buffer_size),memzero(p->tx_buffers,tx_buffer_size);
	for(unsigned i=0;i<R8169_RX_RING_SIZE;i++){
		p->rx_desc[i].address=p->rx_buffers_dma+i*R8169_BUFFER_SIZE;
		p->rx_desc[i].opts1=R8169_DESC_OWN|R8169_BUFFER_SIZE|
			(i==R8169_RX_RING_SIZE-1?R8169_DESC_RING_END:0);
	}
	for(unsigned i=0;i<R8169_TX_RING_SIZE;i++)
		p->tx_desc[i].address=p->tx_buffers_dma+i*R8169_BUFFER_SIZE;
	p->rx_next=p->tx_next=p->tx_clean=p->tx_used=0;
	dma_sync_single_for_device(p->dma_dev,p->rx_buffers_dma,rx_buffer_size,
		DMA_FROM_DEVICE);
	dma_sync_single_for_device(p->dma_dev,p->tx_buffers_dma,tx_buffer_size,
		DMA_TO_DEVICE);
	dma_sync_single_for_device(p->dma_dev,p->rx_desc_dma,rx_desc_size,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(p->dma_dev,p->tx_desc_dma,tx_desc_size,
		DMA_BIDIRECTIONAL);
}

static uint32_t r8169_rx_mode(uint32_t flags){
	uint32_t mode=R8169_RX_FIFO_NONE|R8169_RX_DMA_BURST|
		R8169_RX_ACCEPT_PHYS|R8169_RX_ACCEPT_BCAST;
	if(flags&NETDEV_F_PROMISC)mode|=R8169_RX_ACCEPT_ALL|R8169_RX_ACCEPT_MCAST;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))
		mode|=R8169_RX_ACCEPT_MCAST;
	return mode;
}

static int r8169_hw_start(r8169_private*p){
	uint16_t cplus;
	int r=r8169_reset(p);
	if(r)return r;
	r8169_program_mac(p,p->netdev->dev_addr);
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write16(p,R8169_INTR_STATUS,UINT16_MAX);
	r8169_write8(p,R8169_CFG9346,R8169_CFG_UNLOCK);
	cplus=r8169_read16(p,R8169_CPLUS_CMD)|R8169_CPLUS_MULTI_RW;
	if((p->rx_desc_dma|p->tx_desc_dma|p->rx_buffers_dma|p->tx_buffers_dma)>>32)
		cplus|=R8169_CPLUS_DAC;
	r8169_write16(p,R8169_CPLUS_CMD,cplus);
	r8169_write16(p,R8169_INTR_MITIGATE,0);
	r8169_write16(p,R8169_RX_MAX_SIZE,R8169_BUFFER_SIZE+1U);
	r8169_write32(p,R8169_TX_DESC_HIGH,(uint32_t)(p->tx_desc_dma>>32));
	r8169_write32(p,R8169_TX_DESC_LOW,(uint32_t)p->tx_desc_dma);
	r8169_write32(p,R8169_RX_DESC_HIGH,(uint32_t)(p->rx_desc_dma>>32));
	r8169_write32(p,R8169_RX_DESC_LOW,(uint32_t)p->rx_desc_dma);
	r8169_write8(p,R8169_TX_THRESHOLD,0x3f);
	r8169_write32(p,R8169_TX_CONFIG,R8169_TX_IFG96|R8169_TX_DMA_BURST);
	r8169_write32(p,R8169_RX_CONFIG,r8169_rx_mode(p->netdev->flags));
	r8169_write32(p,R8169_MAR0,UINT32_MAX);
	r8169_write32(p,R8169_MAR0+4,UINT32_MAX);
	r8169_write8(p,R8169_CFG9346,0);
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_TX_ENABLE|R8169_CMD_RX_ENABLE);
	r8169_flush(p);
	return 0;
}

static void r8169_tx_reclaim_locked(r8169_private*p){
	while(p->tx_used){
		unsigned index=p->tx_clean;
		r8169_desc*d=&p->tx_desc[index];
		dma_sync_single_for_cpu(p->dma_dev,
			p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		if(d->opts1&R8169_DESC_OWN){
			dma_sync_single_for_device(p->dma_dev,
				p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
			break;
		}
		d->opts1=d->opts2=0;
		d->address=p->tx_buffers_dma+index*R8169_BUFFER_SIZE;
		dma_sync_single_for_device(p->dma_dev,
			p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		p->tx_clean=(index+1)%R8169_TX_RING_SIZE,p->tx_used--;
	}
}

static bool r8169_rx_process(r8169_private*p){
	unsigned count=0;
	while(count++<R8169_RX_BUDGET){
		r8169_desc*d;
		uint32_t status,length,index;
		uint8_t*packet;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);return false;
		}
		index=p->rx_next,d=&p->rx_desc[index];
		dma_sync_single_for_cpu(p->dma_dev,
			p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		status=d->opts1;
		if(status&R8169_DESC_OWN){
			dma_sync_single_for_device(p->dma_dev,
				p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
			spinlock_unlock_irqrestore(&p->lock,flags);return false;
		}
		length=status&R8169_DESC_LENGTH;
		packet=p->rx_buffers+index*R8169_BUFFER_SIZE;
		dma_sync_single_for_cpu(p->dma_dev,
			p->rx_buffers_dma+index*R8169_BUFFER_SIZE,R8169_BUFFER_SIZE,
			DMA_FROM_DEVICE);
		spinlock_unlock_irqrestore(&p->lock,flags);
		if((status&(R8169_DESC_RX_ERROR|R8169_DESC_RX_RUNT|R8169_DESC_RX_CRC))||
		   (status&(R8169_DESC_FIRST|R8169_DESC_LAST))!=
			(R8169_DESC_FIRST|R8169_DESC_LAST)||length<8||
		   length>p->netdev->mtu+R8169_ETH_HLEN+4)
			r8169_stat_error(p,true);
		else (void)ethernet_receive(p->netdev,packet,length-4);
		flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);return false;
		}
		dma_sync_single_for_device(p->dma_dev,
			p->rx_buffers_dma+index*R8169_BUFFER_SIZE,R8169_BUFFER_SIZE,
			DMA_FROM_DEVICE);
		d->opts2=0;
		d->opts1=R8169_DESC_OWN|R8169_BUFFER_SIZE|
			(index==R8169_RX_RING_SIZE-1?R8169_DESC_RING_END:0);
		dma_sync_single_for_device(p->dma_dev,
			p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		p->rx_next=(index+1)%R8169_RX_RING_SIZE;
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	{
		unsigned index=p->rx_next;
		dma_sync_single_for_cpu(p->dma_dev,
			p->rx_desc_dma+index*sizeof(r8169_desc),sizeof(r8169_desc),
			DMA_BIDIRECTIONAL);
		bool ready=!(p->rx_desc[index].opts1&R8169_DESC_OWN);
		dma_sync_single_for_device(p->dma_dev,
			p->rx_desc_dma+index*sizeof(r8169_desc),sizeof(r8169_desc),
			DMA_BIDIRECTIONAL);
		return ready;
	}
}

static void r8169_update_link(r8169_private*p){
	uint8_t status=r8169_read8(p,R8169_PHY_STATUS);
	bool link=!!(status&R8169_PHY_LINK);
	if(link!=p->link_up){
		unsigned speed=status&R8169_PHY_1000?1000:
			status&R8169_PHY_100?100:10;
		p->link_up=link;
		if(link)log_info("%s: link up, %u Mbps, %s duplex",p->netdev->name,
			speed,status&R8169_PHY_FULL?"full":"half");
		else log_info("%s: link down",p->netdev->name);
	}
	(void)netdev_set_carrier(p->netdev,link);
}

static int r8169_worker(void*arg){
	r8169_private*p=arg;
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
		if(pending&R8169_INT_TX){
			flags=spinlock_lock_irqsave(&p->lock);
			r8169_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if((pending&R8169_INT_RX)&&r8169_rx_process(p))pending|=R8169_INT_RX;
		if(pending&R8169_INT_LINK)r8169_update_link(p);
		if(pending&R8169_INT_ERROR)r8169_stat_error(p,true);
		if(pending&R8169_INT_TX_ERROR)r8169_stat_error(p,false);

		flags=spinlock_lock_irqsave(&p->lock);
		if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			uint16_t status=r8169_read16(p,R8169_INTR_STATUS)&R8169_INT_MASK;
			if(status){r8169_write16(p,R8169_INTR_STATUS,status);p->pending|=status;}
			if(pending&R8169_INT_RX)p->pending|=R8169_INT_RX;
			if(!p->pending)r8169_write16(p,R8169_INTR_MASK,R8169_INT_MASK);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

static bool r8169_interrupt(unsigned irq,void*arg){
	r8169_private*p=arg;
	uint16_t status;
	bool running;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE);
	if(!running){__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);return false;}
	status=r8169_read16(p,R8169_INTR_STATUS)&R8169_INT_MASK;
	if(!status||status==UINT16_MAX){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);return false;
	}
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write16(p,R8169_INTR_STATUS,status);
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->pending|=status;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

static r8169_private*r8169_from_netdev(net_device*dev){
	return dev?*(r8169_private**)netdev_priv(dev):NULL;
}

static int r8169_open(net_device*dev){
	r8169_private*p=r8169_from_netdev(dev);
	int r;
	if(unlikely(!p))RET(ENODEV);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	if((r=r8169_alloc_rings(p))!=0)return r;
	r8169_init_rings(p);
	if((r=r8169_hw_start(p))!=0)goto rings;
	p->pending=0,p->worker_stopping=false;
	if(!(p->worker=task_create_kernel_ex(
		"r8169-rx",r8169_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;goto hardware;
	}
	if((r=task_start(p->worker))!=0){task_free(p->worker);p->worker=NULL;goto hardware;}
	if((r=irq_register(p->irq,r8169_interrupt,p,"r8169"))!=0)goto worker;
	p->irq_registered=true;
	__atomic_store_n(&p->running,true,__ATOMIC_RELEASE);
	(void)r8169_read16(p,R8169_INTR_STATUS);
	irq_enable(p->irq);
	r8169_write16(p,R8169_INTR_MASK,R8169_INT_MASK);
	r8169_update_link(p);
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
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write8(p,R8169_CHIP_CMD,0);
rings:
	r8169_free_rings(p);
	return r;
}

static int r8169_stop(net_device*dev){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	if(!p||!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	r8169_write16(p,R8169_INTR_MASK,0);
	__atomic_store_n(&p->running,false,__ATOMIC_RELEASE);
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_STOP_REQ);
	p->worker_stopping=true,p->pending=0;
	wait_queue_wake_all(&p->worker_wait);
	r8169_flush(p);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		(void)irq_unregister_handler(p->irq,r8169_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker)(void)task_join(p->worker,NULL);
	p->worker=NULL;
	(void)r8169_reset(p);
	r8169_free_rings(p);
	p->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int r8169_start_xmit(net_device*dev,const void*packet,size_t length){
	r8169_private*p=r8169_from_netdev(dev);
	r8169_desc*d;
	unsigned index;
	uint8_t*buffer;
	uintn_t flags;
	size_t wire_length=length<60?60:length;
	if(unlikely(!p||!packet||length<R8169_ETH_HLEN||
	   length>dev->mtu+R8169_ETH_HLEN||wire_length>R8169_BUFFER_SIZE))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);RET(ENETDOWN);
	}
	r8169_tx_reclaim_locked(p);
	if(p->tx_used>=R8169_TX_RING_SIZE-1){
		spinlock_unlock_irqrestore(&p->lock,flags);RET(ENOSPC);
	}
	index=p->tx_next,d=&p->tx_desc[index];
	buffer=p->tx_buffers+index*R8169_BUFFER_SIZE;
	memzero(buffer,wire_length),memcpy(buffer,packet,length);
	dma_sync_single_for_device(p->dma_dev,
		p->tx_buffers_dma+index*R8169_BUFFER_SIZE,wire_length,DMA_TO_DEVICE);
	d->address=p->tx_buffers_dma+index*R8169_BUFFER_SIZE;
	d->opts2=0;
	d->opts1=R8169_DESC_OWN|R8169_DESC_FIRST|R8169_DESC_LAST|
		(index==R8169_TX_RING_SIZE-1?R8169_DESC_RING_END:0)|(uint32_t)wire_length;
	dma_sync_single_for_device(p->dma_dev,
		p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	p->tx_next=(index+1)%R8169_TX_RING_SIZE,p->tx_used++;
	r8169_write8(p,R8169_TX_POLL,R8169_TX_POLL_NPQ);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int r8169_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=R8169_MIN_MTU&&mtu<=R8169_MAX_MTU?0:EINVAL;
}

static int r8169_set_mac(net_device*dev,const void*address,size_t length){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))r8169_program_mac(p,address);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int r8169_set_rx_mode(net_device*dev,uint32_t mode){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))
		r8169_write32(p,R8169_RX_CONFIG,r8169_rx_mode(mode));
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops r8169_netdev_ops={
	.open=r8169_open,
	.stop=r8169_stop,
	.start_xmit=r8169_start_xmit,
	.set_mtu=r8169_set_mtu,
	.set_mac_address=r8169_set_mac,
	.set_rx_mode=r8169_set_rx_mode,
};

#define R8169_PCI_ID(_vendor,_device) {\
	.vendor=(_vendor),.device=(_device),\
	.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID\
}

static const struct pci_device_id r8169_pci_ids[]={
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8129),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8136),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8161),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8162),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8167),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8168),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8169),
	R8169_PCI_ID(0x1186,0x4300),
	R8169_PCI_ID(0x1186,0x4302),
	R8169_PCI_ID(0x1259,0xc107),
	R8169_PCI_ID(0x16ec,0x0116),
	{},
};

static int r8169_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++){
		if((pdev->resource[i].flags&PCI_RESOURCE_MEM)&&
		   pci_resource_len(pdev,i)>=R8169_MMIO_MIN){*bar=i;return 0;}
	}
	RET(ENODEV);
}

static int r8169_probe(pci_dev*pdev,const struct pci_device_id*id){
	r8169_private*p=NULL;
	net_device*netdev=NULL;
	uint8_t mac[6];
	uint32_t tx_config;
	int count,r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev,p->irq=-1;
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("r8169-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if((r=r8169_find_bar(pdev,&p->bar))!=0||
	   !(p->mmio=pci_iomap(pdev,p->bar))){r=ENODEV;goto disable;}
	p->mmio_size=pci_resource_len(pdev,p->bar);
	tx_config=r8169_read32(p,R8169_TX_CONFIG);
	if(tx_config==UINT32_MAX){r=EIO;goto disable;}
	p->dma_dev=pdev->bus&&pdev->bus->domain&&pdev->bus->domain->host?
		pdev->bus->domain->host->dev:NULL;
	for(unsigned i=0;i<6;i++)mac[i]=r8169_read8(p,R8169_MAC0+i);
	if(!ethernet_address_valid(mac)){r=EADDRNOTAVAIL;goto disable;}
	pci_set_master(pdev);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count?:ENOSPC;goto disable;}
	p->vectors_allocated=true,p->irq=pci_irq_vector(pdev,0);
	if(p->irq<0){r=ENXIO;goto vectors;}
	if(!(netdev=netdev_alloc(sizeof(r8169_private*),"eth%d",
		&r8169_netdev_ops))){r=ENOMEM;goto vectors;}
	*(r8169_private**)netdev_priv(netdev)=p;
	netdev->parent=p->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=R8169_MAX_MTU;
	netdev->tx_queue_len=R8169_TX_RING_SIZE-1;
	p->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0||
	   (r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info("%s: RTL8169-family controller at BAR%u=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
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

static void r8169_remove(pci_dev*pdev){
	r8169_private*p=pci_get_drvdata(pdev);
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

static pci_driver r8169_driver={
	.name="r8169",
	.id_table=r8169_pci_ids,
	.probe=r8169_probe,
	.remove=r8169_remove,
};

REGISTER_PCI_DRIVER(r8169_driver);
