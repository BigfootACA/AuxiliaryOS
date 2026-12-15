/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_ADC_ADC_ACPI_H
#define KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_ADC_ADC_ACPI_H

#include<stdbool.h>
#include<kernel/firmware/aml-bytes.h>

extern bool qcom_adc_acpi_gen_channel(aml_bytes*channels,const void*fdt,int child);

#endif
