/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"

/* The host harness builds subsets, so it tolerates missing drivers. */
#ifdef ACPI_DT_HOST
#define DRIVER(name) extern const acpi_dt_driver acpi_dt_driver_##name __attribute__((weak));
#else
#define DRIVER(name) extern const acpi_dt_driver acpi_dt_driver_##name;
#endif
#define DRIVERS(X) \
	X(common) X(cpu) X(pep) X(scm) X(timer) X(psci) X(smmu) X(gpio) X(regulator) X(pcie) X(ufs) \
	X(spmi) X(adc) X(fan) X(tsens) X(sdhc) X(usb) X(uart) X(bluetooth) X(lid) X(adsp) X(cdsp) \
	X(ipcc) X(mproc) X(fastrpc) X(llcc) X(rng) X(bam) X(gpi) X(qce) X(i2c) X(spi) X(nanosic) \
	X(novatek) X(fs19xx) X(fingerprint) X(sc96231) X(ktz8866) X(pmic_glink) X(mdss) X(gpu) \
	X(scmi_mailbox) X(scmi_shmem) X(clock) X(pinctrl)
DRIVERS(DRIVER)
#define ENTRY(name) &acpi_dt_driver_##name,

/*
 * Order matters: a node goes to the first driver whose compatible fragment it
 * contains, and later drivers read what earlier ones recorded. Graphics comes
 * after the SMMU, whose name it shares a prefix with; clocks and pins come
 * last because they read the whole namespace.
 */
const acpi_dt_driver*const acpi_dt_drivers[]={DRIVERS(ENTRY)};

const size_t acpi_dt_driver_count=ARRAY_SIZE(acpi_dt_drivers);
