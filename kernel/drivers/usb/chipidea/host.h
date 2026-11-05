#ifndef KERNEL_DRIVERS_USB_CHIPIDEA_HOST_H
#define KERNEL_DRIVERS_USB_CHIPIDEA_HOST_H

#include"ci.h"
#include"../host/ehci.h"
#include<kernel/power/regulator.h>

struct ci_host{
	ci_hdrc*ci;
	ehci_controller ehci;
	phy*lane;
	regulator*vbus;
	bool phy_powered;
	bool vbus_on;
	bool active;
};

#endif
