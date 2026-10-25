/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"

#ifdef ACPI_DT_HOST
#define DRIVER(name,phase) extern const acpi_dt_driver acpi_dt_driver_##name __attribute__((weak));
#else
#define DRIVER(name,phase) extern const acpi_dt_driver acpi_dt_driver_##name;
#endif
#define DRIVERS(X) \
	X(pep,PEP) X(scm,SCM) X(timer,TIMER) X(psci,PSCI) X(smmu,SMMU) \
	X(gpio,GPIO) X(regulator,REGULATOR) X(pcie,PCIE) X(ufs,UFS) \
	X(spmi,SPMI) X(adc,ADC) X(fan,FAN) X(tsens,TSENS) X(sdhc,SDHC) \
	X(usb,USB) X(uart,UART) X(bluetooth,BLUETOOTH) X(lid,LID) \
	X(adsp,ADSP) X(cdsp,CDSP) X(ipcc,IPCC) X(mproc,MPROC) \
	X(fastrpc,FASTRPC) X(llcc,LLCC) X(rng,RNG) X(bam,BAM) X(gpi,GPI) \
	X(qce,QCE) X(i2c,I2C) X(spi,SPI) X(nanosic,NANOSIC) X(novatek,NOVATEK) \
	X(fs19xx,FS19XX) X(fingerprint,FINGERPRINT) X(sc96231,SC96231) \
	X(ktz8866,KTZ8866) X(pmic_glink,PMIC_GLINK) X(mdss,MDSS) X(gpu,GPU) \
	X(scmi_mailbox,SCMI_MAILBOX) X(scmi_shmem,SCMI_SHMEM) \
	X(clock,CLOCK) X(pinctrl,PINCTRL)
DRIVERS(DRIVER)
#define ENTRY(name,phase) &acpi_dt_driver_##name,
#define PHASE(name,phase) ACPI_DT_##phase,

static const acpi_dt_driver*const legacy[]={DRIVERS(ENTRY)};
static const driver_acpi_phase phases[]={DRIVERS(PHASE)};
static driver_acpi_ops callbacks[ARRAY_SIZE(legacy)];
const size_t acpi_dt_legacy_count=ARRAY_SIZE(legacy);

const driver_acpi_ops*acpi_dt_legacy_ops(size_t index){
	const acpi_dt_driver*driver=legacy[index];
	if(!driver)return NULL;
	callbacks[index]=(driver_acpi_ops){
		.dt_order=phases[index],
		.dt_begin=driver->begin,
		.dt_describe=driver->add,
		.dt_end=driver->end,
	};
	return callbacks+index;
}

const driver_acpi_ops*acpi_dt_legacy_for(const void*fdt,int node){
	for(size_t i=0;i<ARRAY_SIZE(legacy);i++){
		const acpi_dt_driver*driver=legacy[i];
		if(!driver||!driver->compatible)continue;
		for(size_t c=0;driver->compatible[c];c++)
			if(acpi_dt_compatible_contains(fdt,node,driver->compatible[c]))return acpi_dt_legacy_ops(i);
	}
	return NULL;
}
