#include "e1000e-netdev-private.h"

int e1000e_quiesce_dma(e1000e_priv*priv,bool*safe){
	uint16_t command;
	int reset_result;
	int config_result;
	if(safe)*safe=false;
	reset_result=e1000e_hw_reset(priv);
	pci_clear_master(priv->pdev);
	config_result=pci_read_config_word(priv->pdev,PCI_COMMAND,&command);
	if(config_result)return config_result;
	if(command&PCI_COMMAND_MASTER)return EBUSY;
	if(reset_result)return reset_result;
	if(safe)*safe=true;
	return 0;
}

void e1000e_free_dma(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	if(priv->tx_buffers)dma_free_coherent(priv->dma_dev,tx_buffer_bytes,priv->tx_buffers,priv->tx_buffers_dma);
	if(priv->rx_buffers)dma_free_coherent(priv->dma_dev,rx_buffer_bytes,priv->rx_buffers,priv->rx_buffers_dma);
	if(priv->tx_ring)dma_free_coherent(priv->dma_dev,tx_desc_bytes,priv->tx_ring,priv->tx_ring_dma);
	if(priv->rx_ring)dma_free_coherent(priv->dma_dev,rx_desc_bytes,priv->rx_ring,priv->rx_ring_dma);
	priv->rx_ring=NULL;
	priv->tx_ring=NULL;
	priv->rx_buffers=NULL;
	priv->tx_buffers=NULL;
}

int e1000e_alloc_dma(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	priv->rx_ring=dma_alloc_coherent(priv->dma_dev,rx_desc_bytes,&priv->rx_ring_dma);
	priv->tx_ring=dma_alloc_coherent(priv->dma_dev,tx_desc_bytes,&priv->tx_ring_dma);
	priv->rx_buffers=dma_alloc_coherent(priv->dma_dev,rx_buffer_bytes,&priv->rx_buffers_dma);
	priv->tx_buffers=dma_alloc_coherent(priv->dma_dev,tx_buffer_bytes,&priv->tx_buffers_dma);
	if(!priv->rx_ring||!priv->tx_ring||!priv->rx_buffers||!priv->tx_buffers){
		e1000e_free_dma(priv);
		RET(ENOMEM);
	}
	if((priv->rx_ring_dma&0x7fU)||(priv->tx_ring_dma&0x7fU)){
		e1000e_free_dma(priv);
		RET(EFAULT);
	}
	return 0;
}

static void e1000e_init_rings(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	memzero(priv->rx_ring,rx_desc_bytes);
	memzero(priv->tx_ring,tx_desc_bytes);
	memzero(priv->rx_buffers,rx_buffer_bytes);
	memzero(priv->tx_buffers,tx_buffer_bytes);
	for(unsigned i=0;i<E1000E_RX_RING_SIZE;i++)
		priv->rx_ring[i].address=e1000e_le64(priv->rx_buffers_dma+(dma_addr_t)i*E1000E_BUFFER_SIZE);
	for(unsigned i=0;i<E1000E_TX_RING_SIZE;i++)
		priv->tx_ring[i].address=e1000e_le64(priv->tx_buffers_dma+(dma_addr_t)i*E1000E_BUFFER_SIZE);
	priv->rx_next=priv->tx_head=priv->tx_tail=priv->tx_used=0;
	dma_sync_single_for_device(priv->dma_dev,priv->rx_buffers_dma,rx_buffer_bytes,DMA_FROM_DEVICE);
	dma_sync_single_for_device(priv->dma_dev,priv->tx_buffers_dma,tx_buffer_bytes,DMA_TO_DEVICE);
	dma_sync_single_for_device(priv->dma_dev,priv->rx_ring_dma,rx_desc_bytes,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(priv->dma_dev,priv->tx_ring_dma,tx_desc_bytes,DMA_BIDIRECTIONAL);
}

void e1000e_configure_rings(e1000e_priv*priv){
	uint32_t rfctl;
	uint32_t rctl;
	uint32_t tctl;
	e1000e_hw_stop(priv);
	e1000e_init_rings(priv);
	for(unsigned i=0;i<128;i++)e1000e_write(priv,E1000E_MTA+i*4U,0);
	e1000e_write(priv,E1000E_RDBAL,(uint32_t)priv->rx_ring_dma);
	e1000e_write(priv,E1000E_RDBAH,(uint32_t)(priv->rx_ring_dma>>32));
	e1000e_write(priv,E1000E_RDLEN,E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring));
	e1000e_write(priv,E1000E_RDH,0);
	e1000e_write(priv,E1000E_RDT,E1000E_RX_RING_SIZE-1U);
	e1000e_write(priv,E1000E_TDBAL,(uint32_t)priv->tx_ring_dma);
	e1000e_write(priv,E1000E_TDBAH,(uint32_t)(priv->tx_ring_dma>>32));
	e1000e_write(priv,E1000E_TDLEN,E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring));
	e1000e_write(priv,E1000E_TDH,0);
	e1000e_write(priv,E1000E_TDT,0);
	e1000e_write(priv,E1000E_TIPG,8U|(8U<<10)|(6U<<20));
	e1000e_write(priv,E1000E_TIDV,0);
	e1000e_write(priv,E1000E_TADV,0);
	e1000e_write(priv,E1000E_RDTR,0);
	e1000e_write(priv,E1000E_RADV,0);
	e1000e_write(priv,E1000E_ITR,2000U);
	/* Legacy descriptors require RFCTL.EXTEN to be clear. */
	rfctl=e1000e_read(priv,E1000E_RFCTL)&~BIT(15);
	if(priv->pdev->irq_mode==PCI_IRQ_MSIX)rfctl|=BIT(12);
	e1000e_write(priv,E1000E_RFCTL,rfctl);
	e1000e_write(priv,E1000E_RXCSUM,0);
	rctl=E1000E_RCTL_BAM|E1000E_RCTL_SECRC;
	tctl=E1000E_TCTL_PSP|E1000E_TCTL_RTLC|E1000E_TCTL_CT(15)|E1000E_TCTL_COLD(64);
	e1000e_write(priv,E1000E_RCTL,rctl);
	e1000e_write(priv,E1000E_TCTL,tctl);
	e1000e_set_rx_filter_locked(priv,priv->netdev->flags);
	if(priv->pdev->irq_mode==PCI_IRQ_MSIX){
		/* 82574 IVAR bytes: RXQ0, TXQ0, and other all use vector 0. */
		e1000e_write(priv,E1000E_IVAR,0x80000000U|((uint32_t)E1000E_IVAR_VALID<<16)|((uint32_t)E1000E_IVAR_VALID<<8)|E1000E_IVAR_VALID);
		priv->irq_mask=E1000E_MSIX_IRQ_MASK;
	}else priv->irq_mask=E1000E_LEGACY_IRQ_MASK;
	(void)e1000e_read(priv,E1000E_STATUS);
}
