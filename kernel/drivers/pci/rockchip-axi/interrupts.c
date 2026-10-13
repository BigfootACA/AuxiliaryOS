/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip RK3399 AXI PCIe interrupt-controller and event handling. */

#include "rockchip-axi-pcie.h"

static void rk_axi_intx_enable(irq_data*data){
	rockchip_axi_pcie*pcie=data?data->chip_data:NULL;
	uint32_t bit;
	if(!pcie||data->hwirq>=4)return;
	bit=(uint32_t)BIT(PCIE_CLIENT_INTR_SHIFT+data->hwirq);
	rk_axi_write(pcie,PCIE_CLIENT_INT_MASK,rk_axi_wm16(bit,0));
}

static void rk_axi_intx_disable(irq_data*data){
	rockchip_axi_pcie*pcie=data?data->chip_data:NULL;
	uint32_t bit;
	if(!pcie||data->hwirq>=4)return;
	bit=(uint32_t)BIT(PCIE_CLIENT_INTR_SHIFT+data->hwirq);
	rk_axi_write(pcie,PCIE_CLIENT_INT_MASK,rk_axi_wm16(bit,bit));
}

static int rk_axi_intx_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_LEVEL_HIGH||type==IRQ_TYPE_NONE?0:ENOTSUP;
}

static int rk_axi_intx_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=1||spec->param[0]>=4)return EINVAL;
	*hwirq=spec->param[0];
	*type=IRQ_TYPE_LEVEL_HIGH;
	return 0;
}

static int rk_axi_intx_map(irq_domain*domain,irq_data*data){
	rockchip_axi_pcie*pcie=domain?domain->host_data:NULL;
	if(!pcie||!data||data->hwirq>=4)return ERANGE;
	data->chip=&pcie->intx_chip;
	data->chip_data=pcie;
	return 0;
}

static const irq_domain_ops rk_axi_intx_domain_ops={
	.translate=rk_axi_intx_translate,
	.map=rk_axi_intx_map,
};

static bool rk_axi_intx_irq(unsigned irq,void*arg){
	rockchip_axi_pcie*pcie=arg;
	uint32_t pending;
	bool handled=false;
	(void)irq;
	if(!pcie||!pcie->intx_domain)return false;
	pending=(rk_axi_read(pcie,PCIE_CLIENT_INT_STATUS)&PCIE_CLIENT_INTR_MASK)>>PCIE_CLIENT_INTR_SHIFT;
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1;
		handled=true;
		(void)irq_dispatch_domain(pcie->intx_domain,bit,bit);
	}
	return handled;
}

static void rk_axi_update_txcredit(rockchip_axi_pcie*pcie){
	uint32_t value=rk_axi_read(pcie,PCIE_CORE_TXCREDIT_CFG1);
	value=(value&~PCIE_CORE_TXCREDIT_MUI_MASK)|((24000U>>3)<<16);
	rk_axi_write(pcie,PCIE_CORE_TXCREDIT_CFG1,value);
}

static void rk_axi_clear_bandwidth_irq(rockchip_axi_pcie*pcie){
	uint32_t value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL);
	value|=(PCI_EXP_LNKSTA_LBMS|PCI_EXP_LNKSTA_LABS)<<16;
	rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL,value);
}

static bool rk_axi_system_irq(unsigned irq,void*arg){
	rockchip_axi_pcie*pcie=arg;
	uint32_t status;
	uint32_t core=0;
	uint32_t acknowledge=0;
	(void)irq;
	if(!pcie)return false;
	status=rk_axi_read(pcie,PCIE_CLIENT_INT_STATUS);
	if(status&PCIE_CLIENT_INT_LOCAL){
		core=rk_axi_read(pcie,PCIE_CORE_INT_STATUS)&PCIE_CORE_INT_ALL;
		if(core)rk_axi_write(pcie,PCIE_CORE_INT_STATUS,core);
		acknowledge|=PCIE_CLIENT_INT_LOCAL;
	}
	if(status&PCIE_CLIENT_INT_PHY){
		rk_axi_update_txcredit(pcie);
		rk_axi_clear_bandwidth_irq(pcie);
		acknowledge|=PCIE_CLIENT_INT_PHY;
	}
	if(acknowledge)rk_axi_write(pcie,PCIE_CLIENT_INT_STATUS,acknowledge);
	return acknowledge||core;
}

static bool rk_axi_client_irq(unsigned irq,void*arg){
	rockchip_axi_pcie*pcie=arg;
	uint32_t status;
	uint32_t acknowledge;
	(void)irq;
	if(!pcie)return false;
	status=rk_axi_read(pcie,PCIE_CLIENT_INT_STATUS);
	acknowledge=status&(
		PCIE_CLIENT_INT_LEGACY_DONE|PCIE_CLIENT_INT_MSG|PCIE_CLIENT_INT_HOT_RST|PCIE_CLIENT_INT_DPA|
		PCIE_CLIENT_INT_FATAL_ERR|PCIE_CLIENT_INT_NFATAL_ERR|PCIE_CLIENT_INT_CORR_ERR|PCIE_CLIENT_INT_PHY
	);
	if(acknowledge)rk_axi_write(pcie,PCIE_CLIENT_INT_STATUS,acknowledge);
	return !!acknowledge;
}

static int rk_axi_irq_by_name(rockchip_axi_pcie*pcie,const char*name,unsigned*irq,irq_type*type){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	int index;
	if(!tree)return ENODEV;
	index=fdt_stringlist_search(tree,pcie->dev->of.node,"interrupt-names",name);
	if(index<0)return ENOENT;
	return of_irq_get(&pcie->dev->of,index,irq,type);
}

static int rk_axi_find_interrupt_controller(fdt tree,int node,int*result){
	int child;
	if(!result)return EINVAL;
	for(child=fdt_first_subnode(tree,node);child>=0;child=fdt_next_subnode(tree,child))
		if(fdt_getprop(tree,child,"interrupt-controller",NULL)){
			*result=child;
			return 0;
		}
	return child==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
}

int rk_axi_setup_irqs(rockchip_axi_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	irq_data*parent_data;
	irq_domain*parent;
	irq_type type=IRQ_TYPE_NONE;
	int child;
	int r;
	if(!tree)return ENODEV;
	if((r=rk_axi_find_interrupt_controller(tree,pcie->dev->of.node,&child))!=0)return r;
	if((r=rk_axi_irq_by_name(pcie,"legacy",&pcie->legacy_irq,&type))!=0)return r;
	parent_data=irq_get_data(pcie->legacy_irq);
	parent=parent_data?parent_data->domain:NULL;
	if(!parent)return EPROBE_DEFER;
	pcie->intx_chip=(irq_chip){
		.name="rockchip-axi-pcie-intx",
		.data=pcie,
		.enable=rk_axi_intx_enable,
		.disable=rk_axi_intx_disable,
		.set_type=rk_axi_intx_set_type,
	};
	pcie->intx_domain=irq_domain_create(
		"rockchip-axi-pcie-intx",tree,child,4,&pcie->intx_chip,
		&rk_axi_intx_domain_ops,pcie,parent,0
	);
	if(!pcie->intx_domain)return errno?:ENOMEM;
	for(unsigned i=0;i<4;i++){
		unsigned mapped;
		if((r=irq_domain_create_mapping(pcie->intx_domain,i,IRQ_TYPE_LEVEL_HIGH,&mapped))!=0)return r;
	}
	if((r=irq_register(pcie->legacy_irq,rk_axi_intx_irq,pcie,"rockchip-axi-pcie-intx"))!=0)return r;
	pcie->legacy_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(pcie->legacy_irq,type))!=0)return r;
	irq_enable(pcie->legacy_irq);
	type=IRQ_TYPE_NONE;
	if((r=rk_axi_irq_by_name(pcie,"sys",&pcie->sys_irq,&type))!=0)return r;
	if((r=irq_register(pcie->sys_irq,rk_axi_system_irq,pcie,"rockchip-axi-pcie-sys"))!=0)return r;
	pcie->sys_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(pcie->sys_irq,type))!=0)return r;
	irq_enable(pcie->sys_irq);
	type=IRQ_TYPE_NONE;
	if((r=rk_axi_irq_by_name(pcie,"client",&pcie->client_irq,&type))!=0)return r;
	if((r=irq_register(pcie->client_irq,rk_axi_client_irq,pcie,"rockchip-axi-pcie-client"))!=0)return r;
	pcie->client_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(pcie->client_irq,type))!=0)return r;
	irq_enable(pcie->client_irq);
	return 0;
}

void rk_axi_enable_interrupts(rockchip_axi_pcie*pcie){
	uint32_t value;
	rk_axi_write(pcie,PCIE_CLIENT_INT_STATUS,PCIE_CLIENT_INT_CLI|PCIE_CLIENT_INT_LOCAL);
	rk_axi_write(pcie,PCIE_CORE_INT_STATUS,PCIE_CORE_INT_ALL);
	rk_axi_write(pcie,PCIE_CLIENT_INT_MASK,rk_axi_wm16(PCIE_CLIENT_INT_CLI|PCIE_CLIENT_INT_LOCAL,0));
	rk_axi_write(pcie,PCIE_CORE_INT_MASK,(uint32_t)~(uint32_t)PCIE_CORE_INT_ALL);
	value=rk_axi_read(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL);
	value|=PCI_EXP_LNKCTL_LBMIE|PCI_EXP_LNKCTL_LABIE;
	rk_axi_write(pcie,PCIE_RC_CONFIG_CR+PCI_EXP_LNKCTL,value);
	pcie->interrupts_enabled=true;
}

static void rk_axi_mask_interrupts(rockchip_axi_pcie*pcie){
	if(!pcie||!pcie->apb||(!pcie->interrupts_enabled&&!pcie->sys_registered&&!pcie->legacy_registered&&!pcie->client_registered))return;
	rk_axi_write(
		pcie,PCIE_CLIENT_INT_MASK,
		rk_axi_wm16(PCIE_CLIENT_INT_CLI|PCIE_CLIENT_INT_LOCAL,PCIE_CLIENT_INT_CLI|PCIE_CLIENT_INT_LOCAL)
	);
	rk_axi_write(pcie,PCIE_CORE_INT_MASK,PCIE_CORE_INT_ALL);
	pcie->interrupts_enabled=false;
}

int rk_axi_teardown_irqs(rockchip_axi_pcie*pcie){
	int r;
	int ret=0;
	if(!pcie)return 0;
	rk_axi_mask_interrupts(pcie);
	if(pcie->client_registered){
		irq_disable(pcie->client_irq);
		r=irq_unregister_handler(pcie->client_irq,rk_axi_client_irq,pcie);
		if(r&&!ret)ret=r;
		pcie->client_registered=false;
	}
	if(pcie->sys_registered){
		irq_disable(pcie->sys_irq);
		r=irq_unregister_handler(pcie->sys_irq,rk_axi_system_irq,pcie);
		if(r&&!ret)ret=r;
		pcie->sys_registered=false;
	}
	if(pcie->legacy_registered){
		irq_disable(pcie->legacy_irq);
		r=irq_unregister_handler(pcie->legacy_irq,rk_axi_intx_irq,pcie);
		if(r&&!ret)ret=r;
		pcie->legacy_registered=false;
	}
	if(pcie->intx_domain){
		(void)irq_domain_dispose_mappings(pcie->intx_domain);
		r=irq_domain_remove(pcie->intx_domain);
		if(r&&!ret)ret=r;
		pcie->intx_domain=NULL;
	}
	return ret;
}
