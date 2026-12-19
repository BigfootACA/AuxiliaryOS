/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/connections/spi/qcom-geni-spi/geni-spi.h"
#include <kernel/tests/selftest.h>

static int qcom_geni_spi_selftest(void){
	spi_controller controller={0};
	spi_device spi={.controller=&controller,.chip_select=2,.bits_per_word=8};
	spi_transfer rx={0},tx={0},duplex={0},chain[2]={0};
	geni_spi spi_data={0};
	gpi_spi_config peripheral={0};
	unsigned passed=0,failed=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GENI SPI self test: %s",message);} \
	}while(0)
	device wrapper_dev={0},provider_dev={0},se_dev={.parent=&wrapper_dev};
	geni_wrapper wrapper={.dev=&wrapper_dev};
	dma_device engine={.dev=&provider_dev};
	dma_chan channel={.dev=&provider_dev,.device=&engine};
	spi_data.se=(geni_se){.dev=&se_dev,.wrapper=&wrapper};
	spi_data.tx_channel=spi_data.rx_channel=&channel;
	check(geni_spi_dma_device(&spi_data)==&wrapper_dev,
		"SE SPI payload uses the wrapper DMA device");
	spi_data.gpi_mode=true;
	spi_data.gpi_se_data=true;
	check(geni_spi_dma_device(&spi_data)==&wrapper_dev&&
		geni_spi_dma_device(&spi_data)!=&provider_dev,
		"GPI SPI payload remains on the SE wrapper stream");
	se_dev.parent=NULL;
	check(geni_spi_dma_device(&spi_data)==&wrapper_dev,
		"the resolved wrapper owns payload even with flattened downstream DT nesting");
	spi_transfer count={.len=16};
	check(geni_spi_word_count(&count,8)==16,"byte-aligned word count");
	count.len=10;
	check(geni_spi_word_count(&count,4)==20,"4-bit packing word count");
	check(geni_spi_word_count(&count,10)==5,"10-bit word count uses byte padding");
	check(geni_spi_word_count(&count,12)==6,"12-bit word count uses word packing");
	count.len=20;
	check(geni_spi_word_count(&count,20)==8,"20-bit word count uses word packing");
	count.len=8;
	check(geni_spi_word_count(&count,32)==2,"32-bit word count");
	for(unsigned bits=4;bits<=32;bits++){
		unsigned words=32U%bits?1U:32U/bits;
		check(geni_spi_pack_words(32,bits)==words,
			"FIFO packing follows the mainline divisible-width rule");
	}
	check(geni_spi_pack_words(8,4)==2&&geni_spi_pack_words(8,8)==1,
		"packing honours a narrow FIFO width");
	chain[0].next=&chain[1];
	check(geni_spi_fragmentation(&chain[0]),
		"a chained transfer without cs_change keeps CS asserted");
	chain[0].cs_change=true;
	check(!geni_spi_fragmentation(&chain[0]),
		"cs_change releases CS before the next chained transfer");
	check(!geni_spi_fragmentation(&chain[1]),
		"the last transfer releases CS by default");
	chain[1].cs_change=true;
	check(geni_spi_fragmentation(&chain[1]),
		"a flagged last transfer keeps CS asserted after the message");
	tx.tx_buf=(const void*)0x1000,tx.len=8;
	rx.rx_buf=(void*)0x2000,rx.len=8;
	duplex.tx_buf=(const void*)0x1000,duplex.rx_buf=(void*)0x2000,duplex.len=8;
	check(geni_spi_gpi_config(NULL,&spi,&tx,8,0,0,&peripheral)==ERANGE,
		"GPI configuration rejects a missing controller");
	check(!geni_spi_gpi_config(&spi_data,&spi,&tx,8,3,9,&peripheral)&&
		peripheral.cmd==SPI_TX&&peripheral.rx_len==0&&
		peripheral.word_len==4&&peripheral.pack_en&&
		peripheral.clk_src==3&&peripheral.clk_div==9,
		"a TX-only GPI transfer asks for no RX words");
	check(!geni_spi_gpi_config(&spi_data,&spi,&rx,8,3,9,&peripheral)&&
		peripheral.cmd==SPI_RX&&peripheral.rx_len==8,
		"a read-only GPI transfer programs its RX word count");
	check(!geni_spi_gpi_config(&spi_data,&spi,&duplex,8,3,9,&peripheral)&&
		peripheral.cmd==SPI_DUPLEX&&peripheral.rx_len==0,
		"full-duplex GPI relies on the RX descriptor, not rx_len");
	spi.chip_select=1,spi.mode=SPI_CPOL|SPI_CPHA|SPI_LOOP|SPI_CS_HIGH;
	check(!geni_spi_gpi_config(&spi_data,&spi,&rx,8,1,2,&peripheral)&&
		peripheral.cs==1&&peripheral.loopback_en&&
		peripheral.clock_pol_high&&peripheral.data_pol_high,
		"GPI config carries CS and all SPI mode bits");
	rx.len=10;
	check(!geni_spi_gpi_config(&spi_data,&spi,&rx,10,1,2,&peripheral)&&
		peripheral.word_len==6&&peripheral.rx_len==5,
		"GPI word length and RX count follow a non-aligned BPW");
	rx.len=0;
	check(geni_spi_gpi_config(&spi_data,&spi,&rx,8,1,2,&peripheral)==ERANGE,
		"GPI configuration rejects an empty transfer");
	spi.mode=SPI_CPHA;
	check(!geni_spi_setup(&spi),"a normal SPI device is accepted");
	spi.bits_per_word=3;
	check(geni_spi_setup(&spi)==ENOTSUP,"BPW below four bits is rejected");
	spi.bits_per_word=33;
	check(geni_spi_setup(&spi)==ENOTSUP,"BPW above 32 bits is rejected");
	spi.bits_per_word=8,spi.mode=SPI_3WIRE;
	check(geni_spi_setup(&spi)==ENOTSUP,"3-wire mode is rejected");
	spi.mode=SPI_CPHA,spi.chip_select=GENI_SPI_MAX_CS;
	check(geni_spi_setup(&spi)==EINVAL,"an out-of-range chip select is rejected");
	spi_transfer timeout={.len=100000};
	check(geni_spi_timeout_ms(&timeout,1000000U)==3300U,
		"timeout scales with the transfer at 1 MHz");
	check(geni_spi_timeout_ms(&timeout,100000U)==32100U,
		"timeout scales with the transfer at 100 kHz");
	timeout.len=1;
	check(geni_spi_timeout_ms(&timeout,50000000U)==1000U,
		"timeout never falls below one second");
	log_info("=== Qualcomm GENI SPI self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_geni_spi,"qcom-geni-spi",
	"Qualcomm GENI SPI protocol self test",qcom_geni_spi_selftest,
	SELFTEST_DEFAULT);
