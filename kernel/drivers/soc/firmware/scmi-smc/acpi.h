/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef SCMI_ACPI_H
#define SCMI_ACPI_H
#include<kernel/firmware/acpi-dt.h>
extern const driver_acpi_ops scmi_acpi;
extern bool scmi_acpi_claim_mailbox(acpi_dt_context*context,int node);
#endif
