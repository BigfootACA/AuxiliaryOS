/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/soc/qcom/acpi.h>

/* Removed once the subsystem providers have moved to their runtime owners. */
typedef struct acpi_dt_driver{
	const char*name;
	const char*const*compatible;
	void(*begin)(aml_bytes*scope,acpi_dt_context*context);
	void(*add)(aml_bytes*scope,acpi_dt_context*context,int node,size_t index);
	void(*end)(aml_bytes*scope,acpi_dt_context*context,size_t count);
}acpi_dt_driver;

extern const size_t acpi_dt_legacy_count;
extern const driver_acpi_ops*acpi_dt_legacy_ops(size_t index);
extern const driver_acpi_ops*acpi_dt_legacy_for(const void*fdt,int node);
