/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PCIe state shared by the PCIe and PEP providers. */

#ifndef KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_PCIE_H
#define KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_PCIE_H

#include"../acpi-dt.h"

/*
 * pcie_qcppx_bridge() takes no context, yet firmware that owns PCIe rules the
 * QPPX bridge out; any provider calling it first records whether it does.
 */
extern void pcie_firmware_probe(const acpi_dt_context*context);

#endif
