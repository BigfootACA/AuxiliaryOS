#include<stdlib.h>
#include<string.h>
#include"usb-selftest-private.h"
#include"../../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"

void test_dwc3_core_reset_clocks(void){
	size_t length=DWC3_DCTL+sizeof(uint32_t);
	uint8_t*registers=zalloc(length);
	device dev={.id="dwc3-core-reset-test"};
	int result;
	if(!registers){
		check(false,"allocate DWC3 core reset registers");
		return;
	}
	mmio_write32(registers+DWC3_GSNPSID,0x33310000U);
	mmio_write32(registers+DWC3_GHWPARAMS3,5U);
	mmio_write32(registers+DWC3_GUSB2PHYCFG(0),DWC3_GUSB2PHYCFG_SUSPHY);
	mmio_write32(registers+DWC3_GUSB3PIPECTL(0),DWC3_GUSB3PIPECTL_SUSPHY);
	result=dwc3_prepare_core(&dev,registers,length,USB_ROLE_DEVICE);
	check(result==ETIMEDOUT,"retain the error for a device reset that never completes");
	check(!(mmio_read32(registers+DWC3_GUSB2PHYCFG(0))&DWC3_GUSB2PHYCFG_SUSPHY)&&
		!(mmio_read32(registers+DWC3_GUSB3PIPECTL(0))&DWC3_GUSB3PIPECTL_SUSPHY),
		"clear PHY suspension before waiting for the device reset");
	free(registers);
}
