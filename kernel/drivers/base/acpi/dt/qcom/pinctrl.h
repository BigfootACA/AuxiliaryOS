/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Pin function selectors, per pin controller. */

#ifndef KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_PINCTRL_H
#define KERNEL_DRIVERS_BASE_ACPI_DT_QCOM_PINCTRL_H

#include<stdint.h>
#include<stddef.h>

/* Pins first..last select function with mux value mux. */
typedef struct acpi_pin_function{
	uint16_t first;
	uint16_t last;
	const char*function;
	uint8_t mux;
}acpi_pin_function;

typedef struct acpi_pin_controller{
	const char*compatible;
	const acpi_pin_function*functions;
	size_t count;
}acpi_pin_controller;

extern const acpi_pin_controller*const acpi_pin_controllers[];
extern const size_t acpi_pin_controller_count;
extern bool acpi_pin_function_mux(const void*fdt,int controller,const char*function,uint32_t pin,uint32_t*mux);
extern uint32_t acpi_pin_count(const void*fdt,int controller);

#endif
