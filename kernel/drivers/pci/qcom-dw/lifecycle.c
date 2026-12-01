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
		if((r=gpiod_set_value(pcie->perst[i],asserted^pcie->perst_legacy_active_low[i]))!=0)
			return qcom_pcie_resource_error(pcie,"GPIO set","PERST",r);
	return 0;
}

int qcom_pcie_set_ltssm(qcom_pcie*pcie,bool enable){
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

static int qcom_pcie_begin_link(qcom_pcie*pcie){
	int r;
	if(pcie->cfg->downstream_binding){
		if(pcie->endpoint_latency_ms)qcom_pcie_delay(pcie,pcie->endpoint_latency_ms);
		if((r=qcom_pcie_set_perst(pcie,false))!=0)return r;
		if(pcie->deferred.enabled)task_msleep((pcie->perst_delay_us+999)/1000);
		else usleep(pcie->perst_delay_us);
		dev_debug(pcie->dev,"PCIe PERST released; enabling LTSSM after %u us",pcie->perst_delay_us);
		if((r=qcom_pcie_set_ltssm(pcie,true))!=0)return r;
		pcie->ltssm_enabled=true;
		return 0;
	}
	if((r=qcom_pcie_set_perst(pcie,true))!=0)return r;
	if((r=qcom_pcie_set_ltssm(pcie,true))!=0)return r;
	pcie->ltssm_enabled=true;
	qcom_pcie_delay(pcie,100);
	if((r=qcom_pcie_set_perst(pcie,false))!=0)return r;
	return 0;
}

int qcom_pcie_start_link(qcom_pcie*pcie){
	unsigned limit=pcie->cfg->downstream_binding?100:1000;
	int r=qcom_pcie_begin_link(pcie);
	if(r)return r;
	for(unsigned elapsed=0;elapsed<=limit;elapsed+=5){
		if(qcom_pcie_link_up(pcie))return 0;
		if(elapsed!=limit)msleep(5);
	}
	qcom_pcie_link_diagnostics(pcie);
	return ETIMEDOUT;
}

int qcom_pcie_release(qcom_pcie *pcie)
{
	int r, first = 0;

	if (!pcie)
		return 0;
	/* Keep unwinding after a failure: a half released controller keeps
	 * PHY, reset, clock and supply ownership across the next probe.  The
	 * caller still sees the first error. */
	qcom_pcie_recovery_stop(pcie);
	if (pcie->host_registered || pcie->host.registering || pcie->host.root_bus) {
		r = pci_unregister_host_bridge(&pcie->host);
		if (r)
			first = r;
		else
			pcie->host_registered = false;
	}
	if (pcie->dbi) {
		r = qcom_pcie_cleanup_msi(pcie);
		if (r && !first)
			first = r;
	}
	if (pcie->ltssm_enabled) {
		r = qcom_pcie_set_ltssm(pcie, false);
		if (r && !first)
			first = r;
		if (!r)
			pcie->ltssm_enabled = false;
	}
	r = qcom_pcie_set_perst(pcie, true);
	if (r && !first)
		first = r;
	if (pcie->atu_cleanup_needed)
		qcom_pcie_disable_iatu(pcie);
	if (pcie->power_group) {
		r = pci_pwrctrl_power_off(pcie->power_group);
		if (r && !first)
			first = r;
		r = pci_pwrctrl_destroy(pcie->power_group);
		if (r && !first)
			first = r;
		if (!r)
			pcie->power_group = NULL;
	}
	for (unsigned int i = pcie->port_count; i; i--) {
		qcom_pcie_port *port = &pcie->ports[i - 1U];

		if (port->powered || phy_cleanup_pending(port->lane, PHY_CLEANUP_POWER)) {
			r = phy_power_off_checked(port->lane);
			if (r && !first)
				first = r;
			if (!r)
				port->powered = false;
		}
		if (port->initialized || phy_cleanup_pending(port->lane, PHY_CLEANUP_INIT)) {
			r = phy_exit_checked(port->lane);
			if (r && !first)
				first = r;
			if (!r)
				port->initialized = false;
		}
		r = phy_put_checked(port->lane);
		if (r && !first)
			first = r;
		if (!r) {
			port->lane = NULL;
			pcie->port_count--;
		}
	}
	for (unsigned int i = pcie->reset_count; i; i--) {
		/* Some controllers need AUX clocks before their next reset pulse. */
		if (!pcie->cfg->assert_resets_on_release ||
		    !pcie->reset_touched[i - 1U] || pcie->reset_asserted[i - 1U] ||
		    !pcie->resets[i - 1U])
			continue;
		r = reset_control_assert(pcie->resets[i - 1U]);
		if (r && !first)
			first = r;
		if (!r)
			pcie->reset_asserted[i - 1U] = true;
	}
	if (pcie->resources_enabled && pcie->cfg->ip == QCOM_PCIE_2_1_0) {
		r = qcom_pcie_parf_write(pcie, PARF_PHY_CTRL, PHY_TEST_PWR_DOWN);
		if (r && !first)
			first = r;
	}
	pcie->resources_enabled = false;
	for (unsigned int i = pcie->clock_count; i; i--)
		if (pcie->clocks[i - 1U]) {
			r = clk_disable_unprepare_checked(pcie->clocks[i - 1U]);
			if (r && !first)
				first = r;
			if (!r)
				pcie->clock_enabled[i - 1U] = false;
		}
	for (unsigned int i = pcie->supply_count; i; i--)
		if (pcie->supply_enabled[i - 1U]) {
			r = regulator_disable(pcie->supplies[i - 1U]);
			if (r && !first)
				first = r;
			if (!r)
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
		if (r && !first)
			first = r;
		if (!r) {
			pcie->atu_mapping = 0;
			pcie->atu = NULL;
		}
	}
	if (pcie->ecam_mapping) {
		r = mm_unmap_virt(pcie->ecam_mapping, pcie->config_size);
		if (r && !first)
			first = r;
		if (!r) {
			pcie->ecam_mapping = 0;
			pcie->config = pcie->dbi = pcie->elbi = NULL;
		}
	}
	return first;
}

int qcom_pcie_probe_failed(qcom_pcie*pcie,const char*stage,int error,bool retain){
	int cleanup;
	qcom_pcie_resource_error(pcie,"initialization",stage,error);
	cleanup=qcom_pcie_release(pcie);
	if(cleanup){
		qcom_pcie_resource_error(pcie,"cleanup",stage,cleanup);
		pcie->dev->remove_pending=true;
		pcie->dev->remove_detach_only=false;
		return cleanup;
	}
	if(retain&&error!=EPROBE_DEFER&&error!=ENOMEM){
		dev_debug(pcie->dev,"PCIe enumeration deferred; controller remains bound");
		return 0;
	}
	return error?:EIO;
}

int qcom_pcie_prepare_link(qcom_pcie*pcie){
	const char*stage="PERST assert";
	int r;
	if((r=qcom_pcie_set_perst(pcie,true)))goto fail;
	stage="controller resources enable";
	if((r=qcom_pcie_enable_resources(pcie)))goto fail;
	stage="LTSSM disable";
	if((r=qcom_pcie_set_ltssm(pcie,false)))goto fail;
	stage="PHY power on";
	if((r=qcom_pcie_power_phys(pcie)))goto fail;
	stage="endpoint power on";
	if((r=pci_pwrctrl_power_on(pcie->power_group)))goto fail;
	stage="root port setup";
	if((r=qcom_pcie_setup_root(pcie)))goto fail;
	dev_info(pcie->dev,"PCIe root limits Gen%u x%u",pcie->max_link_speed,pcie->num_lanes);
	stage="controller post init";
	if((r=qcom_pcie_post_init(pcie)))goto fail;
	stage="iATU detection";
	if((r=qcom_pcie_detect_iatu(pcie)))goto fail;
	stage="outbound windows";
	if((r=qcom_pcie_program_windows(pcie)))goto fail;
	stage="stream ID mapping";
	if((r=qcom_pcie_config_sid(pcie)))goto fail;
	return 0;
fail:
	return qcom_pcie_resource_error(pcie,"initialization",stage,r);
}

static int qcom_pcie_publish_link(qcom_pcie*pcie){
	bool up=qcom_pcie_link_up(pcie);
	int r;
	if(up){
		unsigned cap=qcom_pcie_find_capability(pcie,PCI_CAP_ID_EXP);
		uint16_t status=mmio_read16(pcie->dbi+cap+PCI_EXP_LNKSTA);
		dev_info(pcie->dev,"PCIe link up, Gen%u x%u",status&PCI_EXP_LNKSTA_CLS,
			(status&PCI_EXP_LNKSTA_NLW)>>PCI_EXP_LNKSTA_NLW_SHIFT);
		if((r=qcom_pcie_interconnect_update(pcie)))
			qcom_pcie_resource_error(pcie,"interconnect vote","link bandwidth",r);
	}
	if(!qcom_pcie_property_present(pcie,"msi-map")&&!qcom_pcie_property_present(pcie,"msi-parent"))
		if((r=qcom_pcie_setup_msi(pcie)))return r;
	if((r=qcom_pcie_block_ecam(pcie,up)))return r;
	pcie->host.scan_after_reset=true;
	if((r=pci_register_host_bridge(&pcie->host)))return r;
	pcie->host_registered=true;
	if((r=device_dma_handoff_register(&pcie->handoff,pcie->dev,NULL)))return r;
	if((r=qcom_pcie_recovery_init(pcie)))return r;
	dev_info(pcie->dev,"Qualcomm DWC PCIe Gen%u x%u domain %u, buses %u-%u%s",
		pcie->max_link_speed,pcie->num_lanes,pcie->host.domain.number,
		pcie->host.bus_start,pcie->host.bus_end,pcie->native_ecam?" (native ECAM)":"");
	return 0;
}

static int qcom_pcie_async_prepare(qcom_pcie*pcie){
	int r=qcom_pcie_prepare_link(pcie);
	return r?:qcom_pcie_begin_link(pcie);
}

static int qcom_pcie_reacquire(qcom_pcie*pcie){
	fdt tree=of_node_get_fdt(&pcie->dev->of);
	int r;
	pcie->ecam_layout=false;
	pcie->native_ecam=false;
	pcie->shared_io=NULL;
	pcie->consumer_count=0;
	pcie->host.window_count=0;
	if((r=qcom_pcie_parse_host(pcie,tree,pcie->dev->of.node)))return r;
	if((r=pci_pwrctrl_prepare(&pcie->host,&pcie->power_group)))return r;
	if((r=pinctrl_apply_default(pcie->dev))&&r!=ENOENT)return r;
	if((r=qcom_pcie_parse_ranges(pcie,tree,pcie->dev->of.node)))return r;
	if((r=qcom_pcie_map_resources(pcie)))return r;
	if((r=qcom_pcie_interconnect_init(pcie)))return r;
	return qcom_pcie_get_resources(pcie);
}

static const struct qcom_pcie_link_ops qcom_pcie_async_ops={
	.prepare=qcom_pcie_async_prepare,.ready=qcom_pcie_link_up,
	.publish=qcom_pcie_publish_link,.release=qcom_pcie_release,.diagnose=qcom_pcie_link_diagnostics,
	.reacquire=qcom_pcie_reacquire,
};

static int qcom_dw_pcie_probe(device*dev){
	qcom_pcie*pcie;
	const char*stage="host description";
	fdt tree;
	bool internal_msi;
	bool retain=false;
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
	if((r=qcom_pcie_parse_host(pcie,tree,dev->of.node))!=0)goto fail;
	retain=pcie->cfg->downstream_binding&&(pcie->boot_option&QCOM_PCIE_NO_PROBE_ENUMERATION);
	pcie->host.dev=dev;
	pcie->host.sysdata=pcie;
	pcie->host.ops.read=qcom_pcie_config_read;
	pcie->host.ops.write=qcom_pcie_config_write;
	pcie->host.cfg_size=PCI_CFG_SPACE_EXP_SIZE;
	pcie->host.of_fdt=tree;
	pcie->host.of_node=dev->of.node;
	stage="endpoint power control preparation";
	if (!pcie->cfg->firmware_managed) {
		r = pci_pwrctrl_prepare(&pcie->host, &pcie->power_group);
		if (r)
			goto fail;
	} else {
		r = pci_pwrctrl_check_ready(&pcie->host);
		if (r)
			goto fail;
	}
	if(pcie->cfg->downstream_binding&&(pcie->boot_option&QCOM_PCIE_NO_PROBE_ENUMERATION)){
		if(!pci_pwrctrl_has_requirements(pcie->power_group)){
			r=pci_pwrctrl_destroy(pcie->power_group);
			if(r)goto fail;
			pcie->power_group=NULL;
			dev_info(dev,"Qualcomm downstream PCIe enumeration left to the endpoint driver (boot option 0x%x)",pcie->boot_option);
			return 0;
		}
		dev_info(dev,"PCIe enumeration after endpoint power control (boot option 0x%x)",pcie->boot_option);
	}
	stage="pinctrl default";
	r = pinctrl_apply_default(dev);
	if (r && r != ENOENT)
		goto fail;
	stage="ranges";
	r = qcom_pcie_parse_ranges(pcie, tree, dev->of.node);
	if (r)
		goto fail;
	stage="reg-names mapping";
	r = qcom_pcie_map_resources(pcie);
	if (r)
		goto fail;
	internal_msi=!qcom_pcie_property_present(pcie,"msi-map")&&!qcom_pcie_property_present(pcie,"msi-parent");
	if(pcie->cfg->firmware_managed){
		stage="MSI setup";
		if(internal_msi)
			if((r=qcom_pcie_setup_msi(pcie))!=0)goto fail;
		stage="PCI host registration";
		if((r=pci_register_host_bridge(&pcie->host))!=0)goto fail;
		pcie->host_registered=true;
		dev_info(
			dev,"firmware-managed Qualcomm PCIe ECAM domain %u, buses %u-%u",
			pcie->host.domain.number,pcie->host.bus_start,pcie->host.bus_end
		);
		return 0;
	}
	stage="interconnects";
	if((r=qcom_pcie_interconnect_init(pcie))!=0)goto fail;
	stage="controller resources";
	if((r=qcom_pcie_get_resources(pcie))!=0)goto fail;
	/* Link training can wait for an empty slot or an endpoint's power
	 * sequencer, so keep it off the probe path like Linux does. */
	stage="deferred link work";
	pcie->deferred.wait_boot=retain;
	if((r=qcom_pcie_defer_link(pcie,&qcom_pcie_async_ops)))goto fail;
	dev_debug(dev,"PCIe link training queued");
	return 0;
fail:
	return qcom_pcie_probe_failed(pcie,stage,r,retain);
}

static int qcom_dw_pcie_remove(device*dev){
	qcom_pcie*pcie;
	if(unlikely(!dev||!dev->data))return EINVAL;
	pcie=dev->data;
	int r=qcom_pcie_cancel_link(pcie);
	if(r)return r;
	if(pcie->handoff.dev){
		int r=device_dma_handoff_unregister(&pcie->handoff);
		if(r)return r;
	}
	return qcom_pcie_release(pcie);
}

static const qcom_pcie_cfg qcom_cfg_1_0_0={.ip=QCOM_PCIE_1_0_0,.assert_resets_on_release=true};
static const qcom_pcie_cfg qcom_cfg_1_9_0={.ip=QCOM_PCIE_1_9_0,.config_sid=true};
static const qcom_pcie_cfg qcom_cfg_1_9_0_ecam={.ip=QCOM_PCIE_1_9_0,.override_no_snoop=true,.config_sid=true,.ecam_window=true};
static const qcom_pcie_cfg qcom_cfg_1_21_0={.ip=QCOM_PCIE_1_21_0,.no_l0s=true,.override_no_snoop=true};
static const qcom_pcie_cfg qcom_cfg_1_34_0={.ip=QCOM_PCIE_1_34_0,.no_l0s=true,.override_no_snoop=true,.config_sid=true};
static const qcom_pcie_cfg qcom_cfg_2_1_0={.ip=QCOM_PCIE_2_1_0,.assert_resets_on_release=true};
static const qcom_pcie_cfg qcom_cfg_2_3_2={.ip=QCOM_PCIE_2_3_2,.no_l0s=true};
static const qcom_pcie_cfg qcom_cfg_2_3_3={.ip=QCOM_PCIE_2_3_3};
static const qcom_pcie_cfg qcom_cfg_2_4_0={.ip=QCOM_PCIE_2_4_0,.assert_resets_on_release=true};
static const qcom_pcie_cfg qcom_cfg_2_7_0={.ip=QCOM_PCIE_2_7_0};
static const qcom_pcie_cfg qcom_cfg_downstream={
	.ip=QCOM_PCIE_2_7_0,.downstream_binding=true,.config_sid=true,
	.assert_resets_on_release=true,
};
static const qcom_pcie_cfg qcom_cfg_2_9_0={.ip=QCOM_PCIE_2_9_0};
static const qcom_pcie_cfg qcom_cfg_firmware={.ip=QCOM_PCIE_FIRMWARE,.firmware_managed=true};

#endif
static const of_match qcom_dw_pcie_of_match[]={
	OF_MATCH("qcom,pcie-apq8064",&qcom_cfg_2_1_0),
	OF_MATCH("qcom,pcie-apq8084",&qcom_cfg_1_0_0),
	OF_MATCH("qcom,hawi-pcie",&qcom_cfg_1_9_0),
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
