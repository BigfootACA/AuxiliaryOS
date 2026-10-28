// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../drivers/connections/spi/qcom-geni-spi/geni-spi.h"
#undef TAG
#include "../../drivers/connections/i2c/qcom-geni-i2c/geni-i2c-private.h"
#undef TAG
#define TAG "geni-spi-dma-test"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static int geni_spi_dma_selftest(void){
	device wrapper_dev={.id="se-wrapper-fixture"};
	device engine_dev={.id="dma-provider-fixture"};
	device se_dev={.id="se-fixture",.parent=&wrapper_dev};
	geni_wrapper wrapper={.dev=&wrapper_dev};
	dma_device engine={.dev=&engine_dev};
	dma_chan tx={.device=&engine};
	geni_spi spi={.se={.dev=&se_dev,.wrapper=&wrapper},.tx_channel=&tx};
	passed=failed=0;
	check(geni_spi_dma_device(&spi)==&wrapper_dev,
		"SE DMA maps through its wrapper even when a channel is present");
	spi.gpi_mode=true;
	check(geni_spi_dma_device(&spi)==&engine_dev,
		"GPI maps through the channel provider's distinct IOMMU stream");
	spi.tx_channel=NULL;
	check(!geni_spi_dma_device(&spi),"missing GPI channel cannot fall back to the SE stream");
	spi.tx_channel=&tx;
	tx.device=NULL;
	check(!geni_spi_dma_device(&spi),"missing DMA engine cannot silently select direct DMA");
	tx.device=&engine;
	engine.dev=NULL;
	check(!geni_spi_dma_device(&spi),"missing provider device is rejected");
	spi.gpi_mode=false;
	check(geni_spi_dma_device(&spi)==&wrapper_dev,
		"returning to SE DMA restores the wrapper's mapping context");
	geni_i2c i2c={.se={.dev=&se_dev,.wrapper=&wrapper},.tx_channel=&tx};
	check(geni_i2c_dma_device(&i2c)==&wrapper_dev,"I2C SE DMA keeps its wrapper");
	engine.dev=&engine_dev;
	i2c.gpi_mode=true;
	check(geni_i2c_dma_device(&i2c)==&engine_dev,"I2C GPI uses the same provider rule");
	i2c.tx_channel=NULL;
	check(!geni_i2c_dma_device(&i2c),"I2C GPI cannot silently select direct DMA");
	log_info("GENI SPI DMA self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(geni_spi_dma,"geni-spi-dma",
	"GENI SPI DMA master selection",geni_spi_dma_selftest,SELFTEST_DEFAULT);
