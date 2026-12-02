/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SOC_QCOM_ACPI_H
#define KERNEL_SOC_QCOM_ACPI_H

#include<kernel/firmware/acpi-dt.h>

typedef struct dsdt_rpmh_rail_id{
	char pmic;
	const char*kind;
	uint32_t index;
}dsdt_rpmh_rail_id;

extern const driver_acpi_ops qcom_bluetooth_acpi;
extern bool dsdt_rpmh_rail(const void*fdt,int regulator,dsdt_rpmh_rail_id*rail);
extern bool dsdt_rpmh_initial_mode(const void*fdt,int regulator,uint64_t*mode);
extern bool gpi_block_number(const void*fdt,int node,size_t*block);
extern bool gpi_dma_engine(const void*fdt,const uint32_t*dmas,int length,size_t*block,uint32_t*engine);
extern bool dsdt_add_supply_ready(aml_bytes*device,const void*fdt,int node,const char*const*supplies,size_t count);

#define DSDT_NANOSIC_DEVICE "N803"
#define DSDT_NANOSIC_PATH "\\_SB.N803"
#define DSDT_NOVATEK_DEVICE "NTVT"
#define DSDT_NOVATEK_PATH "\\_SB.NTVT"
#define DSDT_BLUETOOTH_PATH "\\_SB.BTH0"
#define DSDT_FINGERPRINT_DEVICE "FPNT"
#define DSDT_FINGERPRINT_PATH "\\_SB.FPNT"
#define DSDT_FIRMWARE_PATH "\\_SB.SOCP"
#define DSDT_PMIC_GPIO_PATH DSDT_SYSTEM_BUS ".PM01"
#define SPMI_REGISTER_READ_METHOD "PREG"
#define SPMI_REGISTER_READ_PATH DSDT_SYSTEM_BUS ".PMAP.PREG"
#define SPMI_REGISTER_READ_DEVICE DSDT_SYSTEM_BUS ".PMAP"

extern int spmi_pmic_interrupt_pin(const void*fdt,uint32_t sid,uint32_t periph,uint32_t irq,uint16_t*pin);
extern void usb_add_port_capabilities(aml_bytes*port);
extern int pcie_qcppx_bridge(const void*fdt);
extern int pcie_qcppx_root_port(const void*fdt,int bridge);
extern int pcie_wcn_pmu(const void*fdt);

#endif
