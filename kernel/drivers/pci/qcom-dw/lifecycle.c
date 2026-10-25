/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm DesignWare PCIe link lifecycle and platform registration. */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "qcom-dw-pcie.h"
#include <kernel/mm/memory.h>

static int qcom_pcie_set_perst(qcom_pcie*pcie,bool asserted){
	int r;
	for(unsigned i=0;i<pcie->perst_count;i++)
		if((r=gpiod_set_value(pcie->perst[i],asserted^pcie->perst_legacy_active_low[i]))!=0)return r;
	return 0;
}

static int qcom_pcie_set_ltssm(qcom_pcie*pcie,bool enable){
	uint32_t value;
	if(pcie->cfg->ip==QCOM_PCIE_1_0_0||pcie->cfg->ip==QCOM_PCIE_2_1_0){
		if(!pcie->elbi||pcie->elbi_size<ELBI_SYS_CTRL+4U)return EFAULT;
		value=mmio_read32(pcie->elbi+ELBI_SYS_CTRL);
		if(enable)value|=ELBI_SYS_CTRL_LT_ENABLE;
		else value&=~ELBI_SYS_CTRL_LT_ENABLE;
		mmio_write32(pcie->elbi+ELBI_SYS_CTRL,value);
		return 0;
	}
	return qcom_pcie_parf_update(pcie,PARF_LTSSM,PARF_LTSSM_EN,enable?PARF_LTSSM_EN:0);
}

static int qcom_pcie_start_link(qcom_pcie*pcie){
	int r;
	if(pcie->cfg->downstream_binding){
		if(pcie->endpoint_latency_ms)msleep(pcie->endpoint_latency_ms);
		if((r=qcom_pcie_set_perst(pcie,false))!=0)return r;
		usleep(1000);
		if((r=qcom_pcie_set_ltssm(pcie,true))!=0)return r;
		pcie->ltssm_enabled=true;
		for(unsigned elapsed=0;elapsed<=100U;elapsed+=5U){
			if(qcom_pcie_link_up(pcie))return 0;
			if(elapsed!=100U)msleep(5);
		}
		return ETIMEDOUT;
	}
	if((r=qcom_pcie_set_perst(pcie,true))!=0)return r;
	if((r=qcom_pcie_set_ltssm(pcie,true))!=0)return r;
	pcie->ltssm_enabled=true;
	msleep(100);
	if((r=qcom_pcie_set_perst(pcie,false))!=0)return r;
	for(unsigned elapsed=0;elapsed<=1000;elapsed+=20){
		if(qcom_pcie_link_up(pcie))return 0;
		if(elapsed!=1000)msleep(20);
	}
	return ETIMEDOUT;
}

static int qcom_pcie_release(qcom_pcie *pcie)
{
	int r;

	if (!pcie)
		return 0;
	if (pcie->host_registered || pcie->host.registering || pcie->host.root_bus) {
		r = pci_unregister_host_bridge(&pcie->host);
		if (r)
			return r;
		pcie->host_registered = false;
	}
	if (pcie->dbi) {
		r = qcom_pcie_cleanup_msi(pcie);
		if (r)
			return r;
	}
	if (pcie->ltssm_enabled) {
		r = qcom_pcie_set_ltssm(pcie, false);
		if (r)
			return r;
		pcie->ltssm_enabled = false;
	}
	r = qcom_pcie_set_perst(pcie, true);
	if (r)
		return r;
	if (pcie->atu_cleanup_needed)
		qcom_pcie_disable_iatu(pcie);
	if (pcie->power_group) {
		r = pci_pwrctrl_power_off(pcie->power_group);
		if (r)
			return r;
		r = pci_pwrctrl_destroy(pcie->power_group);
		if (r)
			return r;
		pcie->power_group = NULL;
	}
	for (unsigned int i = pcie->port_count; i; i--) {
		qcom_pcie_port *port = &pcie->ports[i - 1U];

		if (port->powered || phy_cleanup_pending(port->lane, PHY_CLEANUP_POWER)) {
			r = phy_power_off_checked(port->lane);
			if (r)
				return r;
			port->powered = false;
		}
		if (port->initialized || phy_cleanup_pending(port->lane, PHY_CLEANUP_INIT)) {
			r = phy_exit_checked(port->lane);
			if (r)
				return r;
			port->initialized = false;
		}
		r = phy_put_checked(port->lane);
		if (r)
			return r;
		port->lane = NULL;
		pcie->port_count--;
	}
	for (unsigned int i = pcie->reset_count; i; i--) {
		if (!pcie->reset_touched[i - 1U] || pcie->reset_asserted[i - 1U] ||
		    !pcie->resets[i - 1U])
			continue;
		r = reset_control_assert(pcie->resets[i - 1U]);
		if (r)
			return r;
		pcie->reset_asserted[i - 1U] = true;
	}
	if (pcie->resources_enabled && pcie->cfg->ip == QCOM_PCIE_2_1_0) {
		r = qcom_pcie_parf_write(pcie, PARF_PHY_CTRL, PHY_TEST_PWR_DOWN);
		if (r)
			return r;
	}
	pcie->resources_enabled = false;
	for (unsigned int i = pcie->clock_count; i; i--)
		if (pcie->clock_enabled[i - 1U]) {
			clk_disable_unprepare(pcie->clocks[i - 1U]);
			pcie->clock_enabled[i - 1U] = false;
		}
	for (unsigned int i = pcie->supply_count; i; i--)
		if (pcie->supply_enabled[i - 1U]) {
			r = regulator_disable(pcie->supplies[i - 1U]);
			if (r)
				return r;
			pcie->supply_enabled[i - 1U] = false;
		}
	while (pcie->perst_count) {
		gpiod_put(pcie->perst[--pcie->perst_count]);
		pcie->perst[pcie->perst_count] = NULL;
		pcie->perst_legacy_active_low[pcie->perst_count] = false;
	}
	while (pcie->supply_count) {
		regulator_put(pcie->supplies[--pcie->supply_count]);
		pcie->supplies[pcie->supply_count] = NULL;
	}
	while (pcie->reset_count) {
		reset_control_put(pcie->resets[--pcie->reset_count]);
		pcie->resets[pcie->reset_count] = NULL;
	}
	while (pcie->clock_count) {
		clk_put(pcie->clocks[--pcie->clock_count]);
		pcie->clocks[pcie->clock_count] = NULL;
	}
	qcom_pcie_interconnect_release(pcie);
	if (pcie->atu_mapping) {
		r = mm_unmap_virt(pcie->atu_mapping, pcie->atu_size);
		if (r)
			return r;
		pcie->atu_mapping = 0;
		pcie->atu = NULL;
	}
	if (pcie->ecam_mapping) {
		r = mm_unmap_virt(pcie->ecam_mapping, pcie->config_size);
		if (r)
			return r;
		pcie->ecam_mapping = 0;
		pcie->config = pcie->dbi = pcie->elbi = NULL;
	}
	return 0;
}

static int qcom_dw_pcie_probe(device*dev){
	qcom_pcie*pcie;
	fdt tree;
	bool internal_msi;
	int r;
	if(!dev||!dev->data||!dev->of.match||!dev->of.match->data)return EINVAL;
	pcie=dev->data;
	if (dev->remove_pending || pcie->host_registered || pcie->host.registering ||
	    pcie->power_group)
		return EBUSY;
	tree=of_node_get_fdt(&dev->of);
	if(!tree)return EINVAL;
	memzero(pcie,sizeof(*pcie));
	pcie->dev=dev;
	pcie->cfg=dev->of.match->data;
	spinlock_init(&pcie->config_lock);
	spinlock_init(&pcie->irq_lock);
	spinlock_init(&pcie->msi_lock);
	if((r=qcom_pcie_parse_host(pcie,tree,dev->of.node))!=0)return r;
	if(pcie->cfg->downstream_binding&&(pcie->boot_option&QCOM_PCIE_NO_PROBE_ENUMERATION)){
		dev_info(dev,"Qualcomm downstream PCIe enumeration left to the endpoint driver (boot option 0x%x)",pcie->boot_option);
		return 0;
	}
	pcie->host.dev=dev;
	pcie->host.sysdata=pcie;
	pcie->host.ops.read=qcom_pcie_config_read;
	pcie->host.ops.write=qcom_pcie_config_write;
	pcie->host.cfg_size=PCI_CFG_SPACE_EXP_SIZE;
	pcie->host.of_fdt=tree;
	pcie->host.of_node=dev->of.node;
	if (!pcie->cfg->firmware_managed) {
		r = pci_pwrctrl_prepare(&pcie->host, &pcie->power_group);
		if (r)
			goto fail;
	} else {
		r = pci_pwrctrl_check_ready(&pcie->host);
		if (r)
			return r;
	}
	r = pinctrl_apply_default(dev);
	if (r && r != ENOENT)
		goto fail;
	r = qcom_pcie_parse_ranges(pcie, tree, dev->of.node);
	if (r)
		goto fail;
	r = qcom_pcie_map_resources(pcie);
	if (r)
		goto fail;
	internal_msi=!qcom_pcie_property_present(pcie,"msi-map")&&!qcom_pcie_property_present(pcie,"msi-parent");
	if(pcie->cfg->firmware_managed){
		if(internal_msi)
			if((r=qcom_pcie_setup_msi(pcie))!=0)goto fail;
		if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
		pcie->host_registered=true;
		dev_info(
			dev,"firmware-managed Qualcomm PCIe ECAM domain %u, buses %u-%u",
			pcie->host.domain.number,pcie->host.bus_start,pcie->host.bus_end
		);
		return 0;
	}
	if((r=qcom_pcie_interconnect_init(pcie))!=0)goto fail;
	if((r=qcom_pcie_get_resources(pcie))!=0)goto fail;
	if((r=qcom_pcie_set_perst(pcie,true))!=0)goto fail;
	if(pcie->cfg->downstream_binding)usleep(1000);
	if((r=qcom_pcie_enable_resources(pcie))!=0)goto fail;
	if((r=qcom_pcie_power_phys(pcie))!=0)goto fail;
	r = pci_pwrctrl_power_on(pcie->power_group);
	if (r)
		goto fail;
	if((r=qcom_pcie_post_init(pcie))!=0)goto fail;
	if((r=qcom_pcie_detect_iatu(pcie))!=0)goto fail;
	if((r=qcom_pcie_setup_root(pcie))!=0)goto fail;
	if((r=qcom_pcie_program_windows(pcie))!=0)goto fail;
	if((r=qcom_pcie_config_sid(pcie))!=0)goto fail;
	if(internal_msi)
		if((r=qcom_pcie_setup_msi(pcie))!=0)goto fail;
	if((r=qcom_pcie_start_link(pcie))!=0)dev_warn(dev,"PCIe link did not come up; registering an empty host");
	else if((r=qcom_pcie_interconnect_update(pcie))!=0)
		dev_warn(dev,"failed to update PCIe interconnect vote: %s",strerror(r));
	if((r=qcom_pcie_block_ecam(pcie,qcom_pcie_link_up(pcie)))!=0)goto fail;
	pcie->host.scan_after_reset = true;
	if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
	pcie->host_registered=true;
	if((r=device_dma_handoff_register(&pcie->handoff,dev,NULL))!=0)goto fail;
	dev_info(
		dev,"Qualcomm DWC PCIe Gen%u x%u domain %u, buses %u-%u%s",
		pcie->max_link_speed?:1U,pcie->num_lanes,pcie->host.domain.number,
		pcie->host.bus_start,pcie->host.bus_end,pcie->native_ecam?" (native ECAM)":""
	);
	return 0;
fail:
	{
		int cleanup=qcom_pcie_release(pcie);

		if (cleanup) {
			dev->remove_pending = true;
			dev->remove_detach_only = false;
		}
		return cleanup?:r?:EIO;
	}
}

static int qcom_dw_pcie_remove(device*dev){
	qcom_pcie*pcie;
	if(unlikely(!dev||!dev->data))return EINVAL;
	pcie=dev->data;
	if(pcie->handoff.dev){
		int r=device_dma_handoff_unregister(&pcie->handoff);
		if(r)return r;
	}
	return qcom_pcie_release(pcie);
}

static const qcom_pcie_cfg qcom_cfg_1_0_0={.ip=QCOM_PCIE_1_0_0};
static const qcom_pcie_cfg qcom_cfg_1_9_0={.ip=QCOM_PCIE_1_9_0,.config_sid=true};
static const qcom_pcie_cfg qcom_cfg_1_9_0_ecam={.ip=QCOM_PCIE_1_9_0,.override_no_snoop=true,.config_sid=true,.ecam_window=true};
static const qcom_pcie_cfg qcom_cfg_1_21_0={.ip=QCOM_PCIE_1_21_0,.no_l0s=true,.override_no_snoop=true};
static const qcom_pcie_cfg qcom_cfg_1_34_0={.ip=QCOM_PCIE_1_34_0,.override_no_snoop=true,.config_sid=true};
static const qcom_pcie_cfg qcom_cfg_2_1_0={.ip=QCOM_PCIE_2_1_0};
static const qcom_pcie_cfg qcom_cfg_2_3_2={.ip=QCOM_PCIE_2_3_2,.no_l0s=true};
static const qcom_pcie_cfg qcom_cfg_2_3_3={.ip=QCOM_PCIE_2_3_3};
static const qcom_pcie_cfg qcom_cfg_2_4_0={.ip=QCOM_PCIE_2_4_0};
static const qcom_pcie_cfg qcom_cfg_2_7_0={.ip=QCOM_PCIE_2_7_0};
static const qcom_pcie_cfg qcom_cfg_downstream={.ip=QCOM_PCIE_2_7_0,.downstream_binding=true};
static const qcom_pcie_cfg qcom_cfg_2_9_0={.ip=QCOM_PCIE_2_9_0};
static const qcom_pcie_cfg qcom_cfg_firmware={.ip=QCOM_PCIE_FIRMWARE,.firmware_managed=true};

#endif
static const of_match qcom_dw_pcie_of_match[]={
	OF_MATCH("qcom,pcie-apq8064",&qcom_cfg_2_1_0),
	OF_MATCH("qcom,pcie-apq8084",&qcom_cfg_1_0_0),
	OF_MATCH("qcom,pcie-ipq4019",&qcom_cfg_2_4_0),
	OF_MATCH("qcom,pcie-ipq5018",&qcom_cfg_2_9_0),
	OF_MATCH("qcom,pcie-ipq6018",&qcom_cfg_2_9_0),
	OF_MATCH("qcom,pcie-ipq8064",&qcom_cfg_2_1_0),
	OF_MATCH("qcom,pcie-ipq8064-v2",&qcom_cfg_2_1_0),
	OF_MATCH("qcom,pcie-ipq8074",&qcom_cfg_2_3_3),
	OF_MATCH("qcom,pcie-ipq8074-gen3",&qcom_cfg_2_9_0),
	OF_MATCH("qcom,pcie-ipq9574",&qcom_cfg_2_9_0),
	OF_MATCH("qcom,pcie-msm8996",&qcom_cfg_2_3_2),
	OF_MATCH("qcom,pcie-qcs404",&qcom_cfg_2_4_0),
	OF_MATCH("qcom,pcie-sa8255p",&qcom_cfg_firmware),
	OF_MATCH("qcom,pcie-sa8540p",&qcom_cfg_1_21_0),
	OF_MATCH("qcom,pcie-sa8775p",&qcom_cfg_1_34_0),
	OF_MATCH("qcom,pcie-sc7280",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sc8180x",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sc8280xp",&qcom_cfg_1_21_0),
	OF_MATCH("qcom,pcie-sdm845",&qcom_cfg_2_7_0),
	OF_MATCH("qcom,pci-msm",&qcom_cfg_downstream),
	OF_MATCH("qcom,pcie-sdx55",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8150",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8250",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8350",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8450-pcie0",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8450-pcie1",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8550",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8650",&qcom_cfg_1_9_0),
	OF_MATCH("qcom,pcie-sm8750",&qcom_cfg_1_9_0_ecam),
	OF_MATCH("qcom,pcie-x1e80100",&qcom_cfg_1_21_0),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_pcie_acpi,qcom_dw_pcie_of_match,false);
#else
extern const struct driver_acpi_ops qcom_pcie_acpi;

static driver qcom_dw_pcie_driver={
	.acpi=&qcom_pcie_acpi,
	.id="qcom-dw-pcie",
	.name="Qualcomm DesignWare PCIe root complex",
	.type=DRIVER_BUS,
	.data_size=sizeof(qcom_pcie),
	.probe=qcom_dw_pcie_probe,
	.remove=qcom_dw_pcie_remove,
	.of=(of_match*)qcom_dw_pcie_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_dw_pcie_driver);
#endif
