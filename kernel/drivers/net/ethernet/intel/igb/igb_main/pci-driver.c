#include "igb-main-private.h"

static void igb_remove(pci_dev*pdev){
	int r=igb_release(pci_get_drvdata(pdev),true);
	WARN_ON(r);
}

static const igb_info igb_82575_copper={"82575",IGB_MAC_82575,IGB_MEDIA_COPPER,4};
static const igb_info igb_82575_serdes={"82575",IGB_MAC_82575,IGB_MEDIA_SERDES,4};
static const igb_info igb_82576_copper={"82576",IGB_MAC_82576,IGB_MEDIA_COPPER,16};
static const igb_info igb_82576_serdes={"82576",IGB_MAC_82576,IGB_MEDIA_SERDES,16};
static const igb_info igb_82580_copper={"82580",IGB_MAC_82580,IGB_MEDIA_COPPER,8};
static const igb_info igb_82580_sgmii={"82580",IGB_MAC_82580,IGB_MEDIA_SGMII,8};
static const igb_info igb_82580_serdes={"82580",IGB_MAC_82580,IGB_MEDIA_SERDES,8};
static const igb_info igb_i350_copper={"I350",IGB_MAC_I350,IGB_MEDIA_COPPER,8};
static const igb_info igb_i350_sgmii={"I350",IGB_MAC_I350,IGB_MEDIA_SGMII,8};
static const igb_info igb_i350_serdes={"I350",IGB_MAC_I350,IGB_MEDIA_SERDES,8};
static const igb_info igb_i354_sgmii={"I354",IGB_MAC_I354,IGB_MEDIA_SGMII,8};
static const igb_info igb_i354_serdes={"I354",IGB_MAC_I354,IGB_MEDIA_SERDES,8};
static const igb_info igb_i210_copper={"I210",IGB_MAC_I210,IGB_MEDIA_COPPER,4};
static const igb_info igb_i210_sgmii={"I210",IGB_MAC_I210,IGB_MEDIA_SGMII,4};
static const igb_info igb_i210_serdes={"I210",IGB_MAC_I210,IGB_MEDIA_SERDES,4};
static const igb_info igb_i211_copper={"I211",IGB_MAC_I211,IGB_MEDIA_COPPER,2};

#define IGB_PCI_ID(_device,_info) { \
	.vendor=IGB_VENDOR_ID,\
	.device=(_device), \
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID, \
	.driver_data=(uintptr_t)&(_info), \
}

static const struct pci_device_id igb_pci_ids[]={
	IGB_PCI_ID(0x1f40,igb_i354_serdes),
	IGB_PCI_ID(0x1f41,igb_i354_sgmii),
	IGB_PCI_ID(0x1f45,igb_i354_serdes),
	IGB_PCI_ID(0x1539,igb_i211_copper),
	IGB_PCI_ID(0x1533,igb_i210_copper),
	IGB_PCI_ID(0x1536,igb_i210_serdes),
	IGB_PCI_ID(0x1537,igb_i210_serdes),
	IGB_PCI_ID(0x1538,igb_i210_sgmii),
	IGB_PCI_ID(0x157b,igb_i210_copper),
	IGB_PCI_ID(0x157c,igb_i210_serdes),
	IGB_PCI_ID(0x1521,igb_i350_copper),
	IGB_PCI_ID(0x1522,igb_i350_serdes),
	IGB_PCI_ID(0x1523,igb_i350_serdes),
	IGB_PCI_ID(0x1524,igb_i350_sgmii),
	IGB_PCI_ID(0x150e,igb_82580_copper),
	IGB_PCI_ID(0x150f,igb_82580_serdes),
	IGB_PCI_ID(0x1527,igb_82580_serdes),
	IGB_PCI_ID(0x1510,igb_82580_serdes),
	IGB_PCI_ID(0x1511,igb_82580_sgmii),
	IGB_PCI_ID(0x1516,igb_82580_copper),
	IGB_PCI_ID(0x0438,igb_82580_sgmii),
	IGB_PCI_ID(0x043a,igb_82580_serdes),
	IGB_PCI_ID(0x043c,igb_82580_serdes),
	IGB_PCI_ID(0x0440,igb_82580_serdes),
	IGB_PCI_ID(0x10c9,igb_82576_copper),
	IGB_PCI_ID(0x150a,igb_82576_copper),
	IGB_PCI_ID(0x1518,igb_82576_serdes),
	IGB_PCI_ID(0x10e6,igb_82576_serdes),
	IGB_PCI_ID(0x10e7,igb_82576_serdes),
	IGB_PCI_ID(0x150d,igb_82576_serdes),
	IGB_PCI_ID(0x1526,igb_82576_copper),
	IGB_PCI_ID(0x10e8,igb_82576_copper),
	IGB_PCI_ID(0x10a7,igb_82575_copper),
	IGB_PCI_ID(0x10a9,igb_82575_serdes),
	IGB_PCI_ID(0x10d6,igb_82575_copper),
	{},
};

static pci_driver igb_driver={
	.name="igb",
	.id_table=igb_pci_ids,
	.probe=igb_probe,
	.quiesce=igb_pci_quiesce,
	.remove=igb_remove,
};

REGISTER_PCI_DRIVER(igb_driver);
