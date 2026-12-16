/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC resources and teardown. */

#include "sdhci-msm.h"

static const char *const qcom_clock_names[QCOM_SDCC_CLOCKS]={
	[QCOM_CLK_CORE]="core",
	[QCOM_CLK_IFACE]="iface",
	[QCOM_CLK_CAL]="cal",
	[QCOM_CLK_SLEEP]="sleep",
	[QCOM_CLK_BUS]="bus",
};

static clk*qcom_sdhci_get_required_clock(
	qcom_sdhci*sdhci,unsigned id
){
	static const char*const legacy_names[2][2]={
		{"core","core_clk"},
		{"iface","iface_clk"},
	};
	clk*clock;
	const char*name=qcom_clock_names[id];
	errno=0;
	clock=clk_get(sdhci->dev,name);
	if(clock||id>QCOM_CLK_IFACE||(
		errno!=ENOENT&&errno!=ENODEV
	))return clock;
	errno=0;
	return clk_get(sdhci->dev,legacy_names[id][1]);
}

bool qcom_sdhci_dt_bool(device *dev,const char *name)
{
	fdt tree=of_node_get_fdt(&dev->of);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

/* A matching name wins; a missing name falls back to the reg index. */
device_mem *qcom_sdhci_resource_by_name(device *dev,const char *name,unsigned fallback)
{
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem *resource;
	int index=-1;
	if(tree&&name)index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)index=(int)fallback;
	for(resource=dev->res;resource&&index>0;resource=resource->next,index--);
	return index==0?resource:NULL;
}

int qcom_sdhci_optional_gpio(device *dev,const char *name,gpio_desc **out)
{
	gpio_desc *gpio;
	int r;
	errno=0;
	gpio=gpiod_get_optional(dev,name,0);
	if(!gpio){
		if(!errno||errno==ENODEV||errno==ENOENT){
			errno=0;
			*out=NULL;
			return 0;
		}
		return errno;
	}
	if((r=gpiod_request(gpio,name))||(r=gpiod_direction_input(gpio))){
		gpiod_put(gpio);
		return r;
	}
	*out=gpio;
	return 0;
}

int qcom_sdhci_optional_regulator(device *dev,const char *name,regulator **out)
{
	regulator *supply;
	const char *alias=NULL;
	if(!strcmp(name,"vmmc"))alias="vdd";
	else if(!strcmp(name,"vqmmc"))alias="vdd-io";
	errno=0;
	supply=regulator_get_optional(dev,name);
	if(!supply){
		if(errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
		if(alias){
			errno=0;
			supply=regulator_get_optional(dev,alias);
			if(!supply&&errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
		}
	}
	errno=0;
	*out=supply;
	return 0;
}

/* The downstream binding passes exactly five DLL HSR cells. */
int qcom_sdhci_parse_dll_hsr(device *dev,qcom_sdhci *sdhci)
{
	fdt tree=of_node_get_fdt(&dev->of);
	const fdt32_t *cells;
	int length;
	if(!tree)return 0;
	cells=fdt_getprop(tree,dev->of.node,"qcom,dll-hsr-list",&length);
	if(!cells)return 0;
	if(length!=QCOM_SDCC_HSR_CELLS*sizeof(fdt32_t))return EINVAL;
	for(unsigned i=0;i<QCOM_SDCC_HSR_CELLS;i++)sdhci->dll_hsr[i]=fdt32_to_cpu(cells[i]);
	sdhci->has_dll_hsr=true;
	return 0;
}

int qcom_sdhci_get_clocks(qcom_sdhci *sdhci)
{
	static const unsigned enable_order[QCOM_SDCC_CLOCKS]={
		QCOM_CLK_BUS,
		QCOM_CLK_IFACE,
		QCOM_CLK_CORE,
		QCOM_CLK_CAL,
		QCOM_CLK_SLEEP,
	};
	int r;
	for(unsigned i=0;i<QCOM_SDCC_CLOCKS;i++){
		bool required=i==QCOM_CLK_CORE||i==QCOM_CLK_IFACE;
		errno=0;
		if(required)sdhci->clocks[i]=qcom_sdhci_get_required_clock(sdhci,i);
		else sdhci->clocks[i]=clk_get_optional(sdhci->dev,qcom_clock_names[i]);
		if(!sdhci->clocks[i]){
			if(required)return errno?:EPROBE_DEFER;
			if(errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
			errno=0;
		}
	}
	errno=0;
	sdhci->xo_clk=clk_get_optional(sdhci->dev,"xo");
	if(!sdhci->xo_clk&&errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
	for(unsigned i=0;i<ARRAY_SIZE(enable_order);i++){
		unsigned id=enable_order[i];
		if(!sdhci->clocks[id])continue;
		if((r=clk_prepare_enable(sdhci->clocks[id])))return r;
		sdhci->clocks_enabled|=BIT(id);
	}
	return 0;
}

int qcom_sdhci_get_reset(qcom_sdhci *sdhci)
{
	int r;
	errno=0;
	sdhci->reset=reset_control_get_optional(sdhci->dev,NULL);
	if(!sdhci->reset)return errno;
	if((r=reset_control_assert(sdhci->reset)))return r;
	usleep(200);
	if((r=reset_control_deassert(sdhci->reset)))return r;
	usleep(200);
	return 0;
}

void qcom_sdhci_detect_regulator_caps(qcom_sdhci *sdhci)
{
	int count;
	if(sdhci->fixed_1v8)sdhci->supports_1v8=true;
	if(!sdhci->vqmmc){
		if(!sdhci->fixed_1v8)sdhci->supports_3v=true;
		return;
	}
	count=regulator_count_voltages(sdhci->vqmmc);
	for(int i=0;i<count;i++){
		int uv=regulator_list_voltage(sdhci->vqmmc,(unsigned)i);
		if(uv>=1700000&&uv<=1950000)sdhci->supports_1v8=true;
		if(uv>=2700000&&uv<=3600000)sdhci->supports_3v=true;
	}
	if(!sdhci->supports_1v8&&!sdhci->supports_3v){
		sdhci->supports_1v8=sdhci->fixed_1v8;
		sdhci->supports_3v=!sdhci->fixed_1v8;
	}
}

int qcom_sdhci_release(qcom_sdhci *sdhci)
{
	uint64_t deadline;
	bool busy;
	uintn_t flags;
	int r;
	if (!sdhci)
		return 0;
	if ((r=qcom_sdhci_quiesce(sdhci))!=0)
		return r;
	deadline=timer_is_initialized()?
		timer_read_milliseconds()+QCOM_SDCC_RELEASE_TIMEOUT_MS:0;
	for (;;) {
		flags=spinlock_lock_irqsave(&sdhci->lock);
		busy=sdhci->request||sdhci->preparing||sdhci->finishing||
			sdhci->worker_running||sdhci->quiescing;
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		if (!busy)
			break;
		if (!sdhci->request_wq||!timer_is_initialized())
			return EBUSY;
		{
			uint64_t now=timer_read_milliseconds();
			if (now>=deadline)
				return EBUSY;
			if (wait_for_completion_timeout(&sdhci->worker_idle,
				deadline-now)==ENOTSUP)
				return EBUSY;
		}
	}
	if ((r=qcom_sdhci_cqe_quiesce(sdhci))!=0)
		return r;
	if ((r=qcom_sdhci_crypto_release(sdhci))!=0)
		return r;
	qcom_sdhci_cqe_free(sdhci);
	if (sdhci->hc_irq_registered) {
		irq_disable(sdhci->hc_irq);
		(void)irq_unregister_handler(sdhci->hc_irq, qcom_sdhci_hc_irq,
					     sdhci);
		sdhci->hc_irq_registered = false;
	}
	if (sdhci->pwr_irq_registered) {
		irq_disable(sdhci->pwr_irq);
		(void)irq_unregister_handler(sdhci->pwr_irq,
					     qcom_sdhci_pwr_irq, sdhci);
		sdhci->pwr_irq_registered = false;
	}
	if (sdhci->request_wq) {
		destroy_workqueue(sdhci->request_wq);
		sdhci->request_wq = NULL;
	}
	qcom_sdhci_power_release(sdhci);
	if (sdhci->mapped)
		dma_unmap_single(sdhci->dev, sdhci->data_dma,
				 sdhci->data_length,
				 sdhci->writing ? DMA_TO_DEVICE :
				 DMA_FROM_DEVICE);
	sdhci->mapped = false;
	sdhci->data_length = 0;
	if (sdhci->adma) {
		dma_free_coherent(sdhci->dev,
				  QCOM_SDCC_ADMA_DESCS * sizeof(*sdhci->adma),
				  sdhci->adma, sdhci->adma_dma);
		sdhci->adma = NULL;
	}
	if (sdhci->powered) {
		if (sdhci->vqmmc)
			(void)regulator_disable(sdhci->vqmmc);
		if (sdhci->vmmc)
			(void)regulator_disable(sdhci->vmmc);
		sdhci->powered = false;
	}
	if (sdhci->wp_gpio) {
		gpiod_free(sdhci->wp_gpio);
		gpiod_put(sdhci->wp_gpio);
		sdhci->wp_gpio = NULL;
	}
	if (sdhci->cd_gpio) {
		gpiod_free(sdhci->cd_gpio);
		gpiod_put(sdhci->cd_gpio);
		sdhci->cd_gpio = NULL;
	}
	if (sdhci->vqmmc) {
		regulator_put(sdhci->vqmmc);
		sdhci->vqmmc = NULL;
	}
	if (sdhci->vmmc) {
		regulator_put(sdhci->vmmc);
		sdhci->vmmc = NULL;
	}
	if (sdhci->reset) {
		(void)reset_control_assert(sdhci->reset);
		reset_control_put(sdhci->reset);
		sdhci->reset = NULL;
	}
	if (sdhci->xo_clk) {
		clk_put(sdhci->xo_clk);
		sdhci->xo_clk = NULL;
	}
	for (unsigned int i = QCOM_SDCC_CLOCKS; i > 0; i--) {
		unsigned int id = i - 1U;

		if (sdhci->clocks_enabled & BIT(id))
			clk_disable_unprepare(sdhci->clocks[id]);
		if (sdhci->clocks[id]) {
			clk_put(sdhci->clocks[id]);
			sdhci->clocks[id] = NULL;
		}
	}
	sdhci->clocks_enabled = 0;
	return 0;
}
