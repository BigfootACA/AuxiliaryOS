// SPDX-License-Identifier: GPL-2.0
#define TAG "tc956x-mac-test"
#include "../../drivers/net/ethernet/stmmac/tc956x/tc956x.h"
#include "../../drivers/net/ethernet/stmmac/stmmac-core/stmmac-core.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-snapshot.h>
#include<kernel/core/boot-info.h>
#include<kernel/storage/eeprom.h>
#include<linux/mii.h>

struct tc_mac_test{
	uint16_t c22[32],mmd[2][32][256],pcs[2][3];
	uint16_t mmd_reg;
	uint16_t seed_debug;
	unsigned indirect,native_copper;
	unsigned checks,failed;
	unsigned sequence,pma_speed_at,pma_type_at,an_at,bmcr_at;
	unsigned fault_hits,fifo_samples,status_samples,up,down;
	int fault_addr,fault_devad,fault_reg;
	bool fault_write;
	bool fault;
	spinlock event_lock;
	wait_queue events;
	stmmac_priv priv;
	struct tc956x_mac mac;
	stmmac_platform_data plat;
	device dev;
};

static void tc_check(struct tc_mac_test*t,bool success,const char*message){
	t->checks++;
	if(!success){t->failed++;log_error("FAIL: %s",message);}
}

static void tc_note(struct tc_mac_test*t,unsigned*counter){
	uintn_t flags=spinlock_lock_irqsave(&t->event_lock);
	(*counter)++;
	wait_queue_wake_all(&t->events);
	spinlock_unlock_irqrestore(&t->event_lock,flags);
}

static unsigned tc_count(struct tc_mac_test*t,unsigned*counter){
	uintn_t flags=spinlock_lock_irqsave(&t->event_lock);
	unsigned count=*counter;
	spinlock_unlock_irqrestore(&t->event_lock,flags);
	return count;
}

static int tc_wait(struct tc_mac_test*t,unsigned*counter,unsigned count){
	uint64_t start=timer_read_milliseconds();
	uintn_t flags=spinlock_lock_irqsave(&t->event_lock);
	int r=0;
	while(*counter<count){
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=2000){r=ETIMEDOUT;break;}
		r=wait_queue_wait_guarded_irqsave_timeout(&t->events,&t->event_lock,&flags,2000-elapsed);
		if(r)break;
	}
	spinlock_unlock_irqrestore(&t->event_lock,flags);
	return r;
}

static bool tc_fault(struct tc_mac_test*t,int addr,int devad,int reg,bool write){
	if(t->fault||(t->fault_addr==addr&&t->fault_devad==devad&&
	   t->fault_reg==reg&&(!t->fault_write||write))){
		tc_note(t,&t->fault_hits);
		return true;
	}
	return false;
}

static int tc_mmd_read(mii_bus*bus,int addr,int devad,uint16_t reg);
static int tc_mmd_write(mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value);

static int tc_read(mii_bus*bus,int addr,int reg){
	struct tc_mac_test*t=bus->private;
	if(addr!=28)return -ENODEV;
	if(reg==MII_BMSR)tc_note(t,&t->status_samples);
	if(reg==0x1e&&t->c22[0x1d]==9)return t->seed_debug;
	if(reg==MII_MMD_DATA&&(t->c22[MII_MMD_CTRL]&MII_MMD_CTRL_NOINCR)){
		t->indirect++;
		return tc_mmd_read(bus,addr,t->c22[MII_MMD_CTRL]&31,t->mmd_reg);
	}
	return tc_fault(t,addr,-1,reg,false)?-EIO:t->c22[reg];
}

static int tc_write(mii_bus*bus,int addr,int reg,uint16_t value){
	struct tc_mac_test*t=bus->private;
	if(addr!=28)return -ENODEV;
	if(tc_fault(t,addr,-1,reg,true))return -EIO;
	if(reg==0x1e&&t->c22[0x1d]==9)t->seed_debug=value;
	if(reg==MII_MMD_DATA){
		if(t->c22[MII_MMD_CTRL]&MII_MMD_CTRL_NOINCR){
			t->indirect++;
			return tc_mmd_write(bus,addr,t->c22[MII_MMD_CTRL]&31,t->mmd_reg,value);
		}
		t->mmd_reg=value;
	}
	if(reg==MII_BMCR){t->bmcr_at=++t->sequence;value&=~BMCR_RESET;}
	t->c22[reg]=value;
	return 0;
}

static uint16_t*tc_register(struct tc_mac_test*t,int addr,int devad,uint16_t reg){
	if(addr==0&&devad==3&&(reg==7||reg==0x8000||reg==0x8007))
		return &t->pcs[0][reg==7?0:reg==0x8000?1:2];
	if(addr==0&&devad==31&&(reg==0||reg==0x8000||reg==0x8001))
		return &t->pcs[1][reg==0?0:reg==0x8000?1:2];
	if(addr!=28&&addr!=29)return NULL;
	return &t->mmd[addr-28][devad][reg&255];
}

static int tc_mmd_read(mii_bus*bus,int addr,int devad,uint16_t reg){
	struct tc_mac_test*t=bus->private;
	uint16_t*value=tc_register(t,addr,devad,reg);
	if(!value)return -ENODEV;
	if(tc_fault(t,addr,devad,reg,false))return -EIO;
	if(addr==29&&devad==1&&reg==0x9072)tc_note(t,&t->fifo_samples);
	return *value;
}

static int tc_mmd_write(mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value){
	struct tc_mac_test*t=bus->private;
	uint16_t*target=tc_register(t,addr,devad,reg);
	if(!target)return -ENODEV;
	if(tc_fault(t,addr,devad,reg,true))return -EIO;
	if(addr==0&&devad==31&&reg==MII_BMCR&&(value&BMCR_RESET))
		memzero(t->pcs,sizeof(t->pcs));
	if(addr==0&&((devad==31&&reg==MII_BMCR)||(devad==3&&reg==0x8000)))value&=~BMCR_RESET;
	if(addr==28){
		unsigned at=++t->sequence;
		if(devad==1&&reg==0)t->pma_speed_at=at;
		if(devad==1&&reg==7)t->pma_type_at=at;
		if(devad==7&&reg==0)t->an_at=at;
	}
	*target=value;
	return 0;
}

static int tc_read_c45(mii_bus*bus,int addr,int devad,uint16_t reg){
	struct tc_mac_test*t=bus->private;
	if(addr==28)t->native_copper++;
	return tc_mmd_read(bus,addr,devad,reg);
}

static int tc_write_c45(mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value){
	struct tc_mac_test*t=bus->private;
	if(addr==28)t->native_copper++;
	return tc_mmd_write(bus,addr,devad,reg,value);
}

struct tc_cell_test{
	struct tc956x_mac mac;
	eeprom_device eeprom;
	device dev;
	uint64_t storage[512];
	fdt tree;
	uint8_t bytes[2048];
	unsigned reads,offset,length;
	int read_error;
};

static int tc_cell_read(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t length){
	struct tc_cell_test*f=eeprom->priv;
	f->reads++;f->offset=offset;f->length=length;
	if(f->read_error)return f->read_error;
	memcpy(buffer,f->bytes+offset,length);
	return 0;
}

static int tc_cell_test(struct tc_mac_test*t){
	static const eeprom_ops ops={.read=tc_cell_read};
	static const uint8_t cells[][ETH_ALEN]={
		{0},{0xff,0xff,0xff,0xff,0xff,0xff},
		{0x01,0x23,0x45,0x67,0x89,0xab},{0x00,0x1b,0x21,0x34,0x56,0x78},
	};
	struct tc_cell_test*f=zalloc(sizeof(*f));
	pci_domain domain={.number=9};
	pci_bus bus={.domain=&domain,.number=5};
	pci_dev pci={.bus=&bus};
	unsigned count=boot_info.pci_mac_count;
	const fdt32_t reference=cpu_to_fdt32(0x7f002001);
	fdt32_t reg[]={cpu_to_fdt32(0x9e),cpu_to_fdt32(ETH_ALEN)};
	of_node firmware;
	uint8_t address[ETH_ALEN],first[ETH_ALEN];
	bool supplied;
	int node,layout,cell,consumer,r=EIO,cleanup;
	if(!f)return ENOMEM;
	boot_info.pci_mac_count=0;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))goto out;
	node=fdt_add_subnode(f->tree,0,"eeprom");
	if(node<0)goto out;
	layout=fdt_add_subnode(f->tree,node,"nvmem-layout");
	if(layout<0||fdt_setprop_string(f->tree,layout,"compatible","fixed-layout")||
	   fdt_setprop_u32(f->tree,layout,"#address-cells",1)||
	   fdt_setprop_u32(f->tree,layout,"#size-cells",1))goto out;
	cell=fdt_add_subnode(f->tree,layout,"mac-address@9e");
	if(cell<0||fdt_setprop(f->tree,cell,"reg",reg,sizeof(reg))||
	   fdt_setprop(f->tree,cell,"phandle",&reference,sizeof(reference)))goto out;
	consumer=fdt_add_subnode(f->tree,0,"ethernet");
	if(consumer<0||fdt_setprop(f->tree,consumer,"nvmem-cells",&reference,sizeof(reference))||
	   fdt_setprop_string(f->tree,consumer,"nvmem-cell-names","mac-address"))goto out;
	firmware=(of_node){.fdt=&f->tree,.node=consumer};
	f->eeprom=(eeprom_device){
		.name="tc956x-mac-cell-ram",.dev=&f->dev,.ops=&ops,.priv=f,
		.size=sizeof(f->bytes),.read_only=true,.of_fdt=f->tree,
		.of_node=fdt_path_offset(f->tree,"/eeprom"),.of_node_valid=true,
	};
	if((r=eeprom_register_device(&f->eeprom))!=0)goto out;
	for(unsigned i=0;i<ARRAYLEN(cells);i++){
		memzero(&f->mac,sizeof(f->mac));
		f->mac.firmware=firmware;
		snprintf(f->dev.id,sizeof(f->dev.id),"tc956x-mac-cell-%u",i);
		memset(f->bytes,0x9b,sizeof(f->bytes));
		memcpy(f->bytes+0x9e,cells[i],ETH_ALEN);
		r = tc956x_mac_address(&f->mac, &f->dev, &pci, address,
					 &supplied);
		tc_check(t,!r&&supplied&&f->offset==0x9e&&f->length==ETH_ALEN&&f->mac.mac_cell_logged,
			"real nvmem lookup reads and reports the six-byte cell at the DT offset");
		if(r)goto out;
		if(i==3)
			tc_check(t,!memcmp(address,cells[i],ETH_ALEN)&&
				!ethernet_address_valid(f->mac.fallback_mac),
				"valid EEPROM MAC is preserved byte for byte without a random fallback");
		else
			tc_check(t,ethernet_address_valid(address)&&(address[0]&3)==2&&
				!memcmp(address,f->mac.fallback_mac,ETH_ALEN),
				"blank or multicast EEPROM MAC selects a random locally administered unicast");
		memcpy(first,address,ETH_ALEN);
		memzero(&f->mac.priv,sizeof(f->mac.priv));
		r = tc956x_mac_address(&f->mac, &f->dev, &pci, address,
					 &supplied);
		tc_check(t,!r&&supplied&&!memcmp(first,address,ETH_ALEN)&&f->mac.mac_cell_logged,
			"probe retry retains the selected MAC and the once-only diagnostic state");
		if(r)goto out;
	}
	{
		struct boot_info saved=boot_info;
		boot_info.pci_mac_count=1;
		boot_info.pci_macs[0]=(struct boot_pci_mac){
			.segment=9,.bus=5,.address={2,3,4,5,6,7},
		};
		memset(f->bytes+0x9e,0xff,ETH_ALEN);
		memzero(&f->mac,sizeof(f->mac));f->mac.firmware=firmware;
		r=tc956x_mac_address(&f->mac,&f->dev,&pci,address,&supplied);
		tc_check(t,!r&&supplied&&!memcmp(address,boot_info.pci_macs[0].address,ETH_ALEN)&&
			!ethernet_address_valid(f->mac.fallback_mac),
			"blank EEPROM uses exact firmware identity without generating a random address");
		boot_info.pci_mac_count=BOOT_PCI_MAC_MAX+1;
		tc_check(t,tc956x_mac_address(&f->mac,&f->dev,&pci,address,&supplied)==EINVAL&&
			!supplied&&!ethernet_address_valid(f->mac.fallback_mac),"blank EEPROM does not hide a corrupt snapshot");
		memcpy(f->bytes+0x9e,cells[3],ETH_ALEN);
		unsigned reads=f->reads;
		tc_check(t,tc956x_mac_address(&f->mac,&f->dev,&pci,address,&supplied)==EINVAL&&!supplied&&f->reads==reads,
			"a valid EEPROM cannot mask an invalid firmware snapshot");
		boot_info.pci_mac_count=1;
		tc_check(t,!tc956x_mac_address(&f->mac,&f->dev,&pci,address,&supplied)&&supplied&&f->reads==reads&&
			!memcmp(address,boot_info.pci_macs[0].address,ETH_ALEN),"a valid snapshot takes precedence over EEPROM");
		boot_info=saved;
		if(r)goto out;
	}
	memzero(&f->mac,sizeof(f->mac));f->mac.firmware=firmware;
	f->read_error=EIO;
	tc_check(t, tc956x_mac_address(&f->mac, &f->dev, &pci, address,
					    &supplied) == EIO &&
		    !supplied && !f->mac.mac_cell_logged &&
		    !ethernet_address_valid(f->mac.fallback_mac),
		 "EEPROM transport errors do not invent blank data");
	f->read_error=0;
	cell=fdt_node_offset_by_phandle(f->tree,0x7f002001);
	reg[1]=cpu_to_fdt32(5);
	if(fdt_setprop(f->tree,cell,"reg",reg,sizeof(reg))){r=EIO;goto out;}
	unsigned reads=f->reads;
	tc_check(t, tc956x_mac_address(&f->mac, &f->dev, &pci, address,
					    &supplied) == EINVAL &&
		    f->reads == reads,
		 "malformed cell length fails before any EEPROM read");
	reg[1]=cpu_to_fdt32(ETH_ALEN);
	if(fdt_setprop(f->tree,cell,"reg",reg,sizeof(reg))){r=EIO;goto out;}
	if((r=eeprom_unregister_device(&f->eeprom))!=0)goto out;
	tc_check(t, tc956x_mac_address(&f->mac, &f->dev, &pci, address,
					    &supplied) == EPROBE_DEFER && !supplied &&
		    !ethernet_address_valid(f->mac.fallback_mac),
		 "a missing nvmem provider defers instead of generating a MAC");
	r=0;
out:
	boot_info.pci_mac_count=count;
	if(f->eeprom.registered){
		cleanup=eeprom_unregister_device(&f->eeprom);
		if(cleanup)return cleanup;
	}
	free(f);
	return r;
}

static void tc_uefi_mac_test(struct tc_mac_test *t)
{
	static const uint8_t expected[ETH_ALEN] = {
		0x02, 0x54, 0x43, 0xb5, 0x95, 0x68
	};
	struct boot_info saved=boot_info;
	pci_domain domain={.number=17};
	pci_bus bus={.domain=&domain,.number=5};
	pci_dev pci={.bus=&bus,.devfn=(6<<3)|1};
	uint8_t address[ETH_ALEN] = {0};
	uint64_t storage[32];
	fdt tree=storage;
	bool supplied;
	int r=fdt_create_empty_tree(tree,sizeof(storage));
	tc_check(t,!r,"create MAC fixture without EEPROM");
	if(r)return;
	t->mac.firmware=(of_node){.fdt=&tree,.node=0};
	boot_info.pci_mac_count=1;
	boot_info.pci_macs[0]=(struct boot_pci_mac){.segment=17,.bus=5,.devfn=pci.devfn};
	memcpy(boot_info.pci_macs[0].address,expected,ETH_ALEN);
	tc_check(t, !ethernet_boot_address(&pci,address) &&
		    !memcmp(address, expected, ETH_ALEN),
		 "boot snapshot supplies the exact PCI function MAC");
	pci.devfn++;
	tc_check(t,ethernet_boot_address(&pci,address)==ENOENT,
		"another function cannot borrow the firmware MAC");
	pci.devfn--,domain.number++;
	tc_check(t,ethernet_boot_address(&pci,address)==ENOENT,
		"another segment cannot borrow the firmware MAC");
	domain.number--;
	boot_info.pci_mac_count=2;
	boot_info.pci_macs[1]=boot_info.pci_macs[0];
	tc_check(t,!ethernet_boot_address(&pci,address),"duplicate identical SNPs agree");
	boot_info.pci_macs[1].address[5]++;
	tc_check(t,ethernet_boot_address(&pci,address)==EEXIST,
		"ambiguous multiport firmware identity is rejected");
	tc_check(t,tc956x_mac_address(&t->mac,&t->dev,&pci,address,&supplied)==EEXIST&&!supplied,
		"conflicting firmware MACs cannot fall back without EEPROM");
	boot_info.pci_mac_count=BOOT_PCI_MAC_MAX+1;
	tc_check(t,tc956x_mac_address(&t->mac,&t->dev,&pci,address,&supplied)==EINVAL&&!supplied,
		"oversized firmware MAC table cannot fall back");
	boot_info.pci_mac_count=1;
	pci.bus=NULL;
	tc_check(t,tc956x_mac_address(&t->mac,&t->dev,&pci,address,&supplied)==EINVAL&&!supplied,
		"missing PCI parent cannot fall back");
	pci.bus=&bus;
	static const uint8_t invalid[][ETH_ALEN]={
		{0},{1,2,3,4,5,6},{0xff,0xff,0xff,0xff,0xff,0xff},
	};
	for(unsigned i=0;i<ARRAYLEN(invalid);i++){
		memcpy(boot_info.pci_macs[0].address,invalid[i],ETH_ALEN);
		tc_check(t,tc956x_mac_address(&t->mac,&t->dev,&pci,address,&supplied)==EINVAL&&!supplied,
			"zero, multicast and broadcast firmware addresses cannot fall back");
	}
	boot_info.pci_mac_count=0;
	tc_check(t,!tc956x_mac_address(&t->mac,&t->dev,&pci,address,&supplied)&&!supplied,
		"only an absent firmware address allows normal fallback");
	t->mac.firmware=(of_node){0};
	boot_info=saved;
}

static void tc_codec_test(struct tc_mac_test*t){
	dma_addr_t encoded=123;
	uint32_t select,rate;
	tc_check(t,!tc956x_mac_encode(NULL,0x123456789,2048,&encoded)&&
		encoded==UINT64_C(0x1123456789),"DMA window retains all high address bits");
	tc_check(t,!tc956x_mac_encode(NULL,TC956X_DMA_MASK,1,&encoded)&&
		encoded==UINT64_C(0x1fffffffff),"last byte of bridge aperture is addressable");
	encoded=123;
	tc_check(t,tc956x_mac_encode(NULL,TC956X_DMA_MASK,2,&encoded)==ERANGE&&encoded==123,
		"crossing aperture fails without publishing an address");
	tc_check(t,tc956x_mac_encode(NULL,UINT64_MAX,2048,&encoded)==ERANGE&&
		tc956x_mac_encode(NULL,0,0,&encoded)==EINVAL,"overflow and empty spans fail");
	tc_check(t,!tc956x_mac_select(PHY_INTERFACE_MODE_USXGMII,SPEED_1000,&select,&rate)&&
		select==8&&rate==1,"USXGMII gigabit uses 10G SerDes with rate adaptation");
	tc_check(t,!tc956x_mac_select(PHY_INTERFACE_MODE_SGMII,SPEED_100,&select,&rate)&&
		select==6&&!rate,"SGMII speed selector does not request USX rate adaptation");
	tc_check(t,tc956x_mac_select(PHY_INTERFACE_MODE_RGMII,SPEED_1000,&select,&rate)==ENOTSUP&&
		tc956x_mac_select(PHY_INTERFACE_MODE_SGMII,SPEED_10000,&select,&rate)==ENOTSUP,
		"unsupported interfaces and rates fail");
}

static void tc_pcs_test(struct tc_mac_test*t,mii_bus*bus){
	struct tc956x_mac*mac=&t->mac;
	memzero(mac,sizeof(*mac));mac->pcs=bus;mac->sgmii_plus=true;
	tc_check(t,!tc956x_pcs_config(mac,PHY_INTERFACE_MODE_SGMII)&&
		(t->pcs[0][0]&15)==1&&(t->pcs[1][0]&BMCR_ANENABLE)&&
		(t->pcs[1][1]&BIT(9)),"SGMII starts MAC-side Clause 37 negotiation");
	tc_check(t,!tc956x_pcs_config(mac,PHY_INTERFACE_MODE_2500BASEX)&&
		(t->pcs[0][0]&15)==1&&!(t->pcs[1][0]&BMCR_ANENABLE)&&
		(t->pcs[1][1]&BIT(2))&&!(t->pcs[1][1]&BIT(9)),
		"2.5G SGMII-plus transition disables 1G autoneg and selects 2.5G");
	tc_check(t,!tc956x_pcs_config(mac,PHY_INTERFACE_MODE_USXGMII)&&
		!(t->pcs[0][0]&15)&&(t->pcs[0][1]&BIT(9)),"USXGMII selects 10GBASE-R PCS");
	tc_check(t,!tc956x_pcs_config(mac,PHY_INTERFACE_MODE_SGMII)&&
		!(t->pcs[0][1]&BIT(9))&&(t->pcs[1][0]&BMCR_ANENABLE),
		"switching back clears USXGMII and restarts SGMII negotiation");
	t->fault=true;
	tc_check(t,tc956x_pcs_config(mac,PHY_INTERFACE_MODE_SGMII)==EIO,
		"PCS transport failures reach the caller");
	t->fault=false;
}

static int tc_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;(void)packet;(void)length;
	return ENOTSUP;
}

static const net_device_ops tc_net_ops={.start_xmit=tc_xmit};

static void tc_forced_test(struct tc_mac_test*t,phy_device*phy){
	const int speeds[]={SPEED_10,SPEED_100,SPEED_1000};
	const uint16_t encodings[]={0,BMCR_SPEED100,BMCR_SPEED1000};
	const uint16_t types[]={15,14,12};
	phy->autoneg=false;
	phy->duplex=DUPLEX_FULL;
	for(unsigned i=0;i<ARRAYLEN(speeds);i++){
		phy->speed=speeds[i];
		t->mmd[0][1][0]=0x647c;
		t->mmd[0][1][7]=0xa53f;
		t->mmd[0][7][0]=0x9540;
		tc_check(t,!phy->drv->config_aneg(phy)&&
			t->mmd[0][1][0]==(0x4400|encodings[i])&&
			t->mmd[0][1][7]==(0xa500|types[i])&&t->mmd[0][7][0]==0x8540&&
			t->c22[MII_BMCR]==(BMCR_FULLDPLX|encodings[i]),
			"forced speed programs PMA type/rate and disables both autoneg controls");
		tc_check(t,t->pma_speed_at<t->pma_type_at&&t->pma_type_at<t->an_at&&
			t->an_at<t->bmcr_at,"forced PMA and C45 AN programming precede BMCR");
	}
	for(unsigned write=0;write<2;write++){
		unsigned before=t->bmcr_at;
		t->fault_addr=28;t->fault_devad=1;t->fault_reg=7;t->fault_write=write;
		tc_check(t,phy->drv->config_aneg(phy)==-EIO&&t->bmcr_at==before,
			"PMA read/write failure prevents a successful forced BMCR update");
	}
	t->fault_addr=-1;
	unsigned before=t->sequence;
	phy->duplex=DUPLEX_HALF;
	tc_check(t,phy->drv->config_aneg(phy)==-ENOTSUP&&t->sequence==before,
		"unsupported half duplex performs no writes");
	phy->duplex=DUPLEX_FULL;phy->speed=SPEED_2500;
	tc_check(t,phy->drv->config_aneg(phy)==-ENOTSUP&&t->sequence==before,
		"unsupported forced 2.5G performs no writes");
	phy->autoneg=true;
}

static void tc_adjust_link(net_device*dev,phy_device*phy){
	struct tc_mac_test*t=phy->adjust_link_data;
	stmmac_adjust_link(dev,phy);
	tc_note(t,phy->link?&t->up:&t->down);
}

static bool tc_carrier(net_device*dev,bool up){
	net_device_info info;
	return !netdev_get_info(dev,&info)&&!!(info.flags&NETDEV_F_RUNNING)==up&&
		info.speed==(up?SPEED_1000:NETDEV_SPEED_UNKNOWN)&&
		info.duplex==(up?NETDEV_DUPLEX_FULL:NETDEV_DUPLEX_UNKNOWN);
}

static int tc_worker_test(struct tc_mac_test*t,phy_device*phy,net_device*netdev){
	static const stmmac_hw_ops ops={.name="RAM PHY link"};
	int r;
	spinlock_init(&t->priv.state_lock);
	mutex_init(&t->priv.link_lock,"tc956x-test-link");
	strlcpy(t->dev.id,"tc956x-link-ram",sizeof(t->dev.id));
	t->priv.dev=&t->dev;t->priv.hw=&ops;t->priv.plat=&t->plat;
	t->priv.netdev=netdev;t->priv.opened=true;
	*(stmmac_priv**)netdev_priv(netdev)=&t->priv;
	if((r=netdev_register(netdev))!=0)return r;
	t->c22[MII_BMSR]|=BMSR_LSTATUS|BMSR_ANEGCOMPLETE;
	t->c22[0x11]=BIT(11)|BIT(13)|(2U<<7);
	t->mmd[0][7][0]=BMCR_ANENABLE;
	if((r=phy_start(phy))!=0)return r;
	tc_check(t,tc_carrier(netdev,true),"real PHY startup publishes the initial MAC carrier");
	for(unsigned stage=0;stage<2;stage++){
		unsigned faults=tc_count(t,&t->fault_hits),down=tc_count(t,&t->down);
		if((r=mutex_lock(&phy->bus->lock))!=0)break;
		t->c22[MII_BMSR]&=~BMSR_LSTATUS;
		t->fault_addr=stage?29:28;
		t->fault_devad=stage?1:-1;t->fault_reg=stage?0x9072:MII_STAT1000;
		t->fault_write=false;
		mutex_unlock(&phy->bus->lock);
		phy_trigger_machine(phy);
		r=tc_wait(t,&t->fault_hits,faults+1);
		tc_check(t,!r&&tc_carrier(netdev,true)&&tc_count(t,&t->down)==down,
			"late seed/FIFO failure keeps the adjusted up carrier pending retry");
		if(r)break;
		if((r=mutex_lock(&phy->bus->lock))!=0)break;
		t->fault_addr=-1;
		mutex_unlock(&phy->bus->lock);
		phy_trigger_machine(phy);
		r=tc_wait(t,&t->down,down+1);
		tc_check(t,!r&&tc_carrier(netdev,false),
			"bus recovery delivers the pending down notification to shared stmmac");
		if(r)break;
		unsigned fifo=tc_count(t,&t->fifo_samples);
		for(unsigned sample=0;sample<2;sample++){
			unsigned before=tc_count(t,&t->status_samples);
			phy_trigger_machine(phy);
			if((r=tc_wait(t,&t->status_samples,before+1))!=0)break;
		}
		tc_check(t,!r&&tc_count(t,&t->down)==down+1&&tc_count(t,&t->fifo_samples)==fifo,
			"stable down samples do not touch the FIFO or repeat the down notification");
		if(r)break;
		unsigned up=tc_count(t,&t->up);
		if((r=mutex_lock(&phy->bus->lock))!=0)break;
		t->c22[MII_BMSR]|=BMSR_LSTATUS;
		mutex_unlock(&phy->bus->lock);
		phy_trigger_machine(phy);
		r=tc_wait(t,&t->up,up+1);
		tc_check(t,!r&&tc_carrier(netdev,true),"PHY worker recovers the next up transition");
		if(r)break;
	}
	int cleanup=phy_stop(phy);
	return r?r:cleanup;
}

static int tc_teardown_test(struct tc_mac_test*t){
	struct tc956x_mac*mac=&t->mac;
	const regmap_config config={.reg_bits=32,.val_bits=32,.reg_stride=4,.max_register=0x3fc};
	uint32_t*registers=zalloc(0x400);
	int r;
	if(!registers)return ENOMEM;
	memzero(mac,sizeof(*mac));
	mac->priv.plat=&mac->plat;
	mac->plat.private=mac;
	mac->pcs_map=regmap_init_mmio(&t->dev,registers,0x400,&config);
	if(!mac->pcs_map){free(registers);return errno;}
	mac->pcs=xpcs_regmap_mdiobus_create(&t->dev,mac->pcs_map,true);
	if(!mac->pcs){regmap_exit(mac->pcs_map);free(registers);return errno;}
	r=mutex_lock(&mac->pcs->lock);
	if(r)return r;
	tc_check(t,tc956x_teardown(&mac->priv)==EBUSY&&mac->pcs&&mac->pcs_map,
		"busy PCS teardown retains the live bus, regmap and provider ownership for retry");
	mutex_unlock(&mac->pcs->lock);
	r=tc956x_teardown(&mac->priv);
	tc_check(t,!r&&!mac->pcs&&!mac->pcs_map&&!mac->phy_reset,
		"quiescent retry releases PCS transport and dependent resources exactly once");
	if(!r)free(registers);
	return r;
}

static int tc_gpio_get(gpio_chip*chip,unsigned offset){
	(void)chip;(void)offset;
	return 0;
}

static int tc_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	(void)value;
	return tc_gpio_get(chip,offset);
}

static int tc_teardown_error_test(struct tc_mac_test*t){
	static const gpio_ops ops={.get=tc_gpio_get,.set=tc_gpio_set,
		.direction_input=tc_gpio_get,.direction_output=tc_gpio_set};
	gpio_chip chip={.label="tc956x-reset-test",.dev=&t->dev,.ops=&ops,.ngpio=1,.base=-1};
	const struct tc956x_resources resources={0};
	regmap unregistered={0};
	struct tc956x_mac*mac=&t->mac;
	int r=gpiochip_add(&chip);
	if(r)return r;
	memzero(mac,sizeof(*mac));
	mac->pcs_map=&unregistered;mac->res=&resources;mac->dirty=true;
	mac->priv.plat=&mac->plat;mac->plat.private=mac;
	mac->phy_reset=gpio_to_desc(&chip,0,0);
	if(!mac->phy_reset){r=errno;gpiochip_remove(&chip);return r;}
	tc_check(t,gpiochip_remove(&chip)==EBUSY,"PHY reset descriptor owns its GPIO provider");
	r=tc956x_teardown(&mac->priv);
	tc_check(t,r==ENOENT&&mac->pcs_map==&unregistered&&!mac->pcs&&!mac->phy_reset,
		"regmap failure retains its handle and first error while releasing the independent GPIO");
	if(mac->phy_reset){gpiod_put(mac->phy_reset);mac->phy_reset=NULL;}
	r=gpiochip_remove(&chip);
	tc_check(t,!r,"regmap failure does not leave the GPIO provider pinned");
	mac->pcs_map=NULL;
	tc_check(t,tc956x_teardown(&mac->priv)==EINVAL&&mac->dirty,
		"port disable failure remains retryable after independent resources are gone");
	return r;
}

static int tc956x_mac_selftest(void){
	struct tc_mac_test*t=zalloc(sizeof(*t));
	mii_bus*bus=mdiobus_alloc();
	int r=ENOMEM;
	if(!t||!bus)goto out;
	t->fault_addr=-1;
	spinlock_init(&t->event_lock);
	t->events=(wait_queue)wait_queue_initiator("tc956x-mac-test");
	bus->private=t;
	bus->read=tc_read;
	bus->write=tc_write;
	bus->read_c45=tc_read_c45;
	bus->write_c45=tc_write_c45;
	if((r=tc_cell_test(t))!=0)goto out;
	tc_codec_test(t);
	tc_uefi_mac_test(t);
	tc_pcs_test(t,bus);
	if((r=tc_teardown_test(t))!=0)goto out;
	if((r=tc_teardown_error_test(t))!=0)goto out;
	r=t->failed?EIO:0;
out:
	if(bus)mdiobus_free(bus);
	if(t){log_info("TC956x MAC self-test: %u checks, %u failures",t->checks,t->failed);free(t);}
	return r;
}

static int qca808x_selftest(void){
	struct tc_mac_test*t=zalloc(sizeof(*t));
	mii_bus*bus=mdiobus_alloc();
	phy_device*phy=NULL;
	net_device*netdev=netdev_alloc(sizeof(stmmac_priv*),"tcm%d",&tc_net_ops);
	int r=ENOMEM;
	if(!t||!bus||!netdev)goto out;
	t->fault_addr=-1;
	spinlock_init(&t->event_lock);
	t->events=(wait_queue)wait_queue_initiator("tc956x-mdio-test");
	bus->private=t;
	bus->read=tc_read;
	bus->write=tc_write;
	bus->read_c45=tc_read_c45;
	bus->write_c45=tc_write_c45;
	t->c22[MII_BMSR]=BMSR_10FULL|BMSR_100FULL|BMSR_ESTATEN|BMSR_LSTATUS|BMSR_ANEGCOMPLETE;
	t->c22[MII_ESTATUS]=ESTATUS_1000_TFULL;
	phy=phy_device_create(bus,28,0x004dd101);
	if(!phy)goto out;
	tc_check(t,!phy_write_mmd(phy,7,0xff,0x1234)&&
		phy_read_mmd(phy,7,0xff)==0x1234&&t->indirect==2&&!t->native_copper,
		"Clause 22 MMD access stays indirect on a bus with native Clause 45");
	phy->is_c45=true;
	tc_check(t,!phy_write_mmd(phy,7,0xff,0x5678)&&
		phy_read_mmd(phy,7,0xff)==0x5678&&t->native_copper==2&&t->indirect==2,
		"Clause 45 PHY MMD access uses the native bus operations");
	phy->is_c45=false;
	t->native_copper=0;
	t->c22[MII_ADVERTISE]=0x1001;
	tc_check(t,!genphy_config_aneg(phy)&&(t->c22[MII_ADVERTISE]&0x1001)==0x1001,
		"generic advertisement preserves extended next page and the selector");
	t->fault_addr=28;t->fault_devad=7;t->fault_reg=0x901d;
	tc_check(t,phy_connect_direct(netdev,phy,tc_adjust_link,PHY_INTERFACE_MODE_SGMII)==EIO&&
		!phy->drv&&!phy->attached_dev,"negative QCA probe MDIO error converts once and rolls back attachment");
	t->fault_addr=-1;
	r=phy_connect_direct(netdev,phy,tc_adjust_link,PHY_INTERFACE_MODE_SGMII);
	if(r)goto out;
	phy->adjust_link_data=t;
	tc_check(t,phy->drv&&!strcmp(phy->drv->name,"Qualcomm QCA8081")&&
		(phy->supported&PHY_FEATURE_2500),"QCA8081 overrides generic PHY and discovers 2.5G");
	if(!phy->drv||!phy->drv->config_aneg||!phy->drv->read_status){r=EIO;goto out;}
	t->fault_addr=28;t->fault_devad=7;t->fault_reg=0x901d;
	tc_check(t,phy->drv->probe(phy)==-EIO,
		"the QCA probe callback itself returns negative MDIO errno");
	t->fault_addr=-1;
	tc_check(t,!phy->drv->config_aneg(phy)&&(t->mmd[0][7][32]&BIT(7))&&
		!t->native_copper&&
		(t->c22[MII_ADVERTISE]&0x1001)==0x1001&&
		!(t->c22[MII_ADVERTISE]&(ADVERTISE_10HALF|ADVERTISE_100HALF))&&
		!(t->c22[MII_CTRL1000]&ADVERTISE_1000HALF),"advertisement enables 2.5G and full duplex");
	t->c22[0x11]=BIT(11)|BIT(13)|(4U<<7);
	t->mmd[0][1][0x72]=0x55aa;t->mmd[1][1][0x72]=0xa155;
	tc_check(t,!phy->drv->read_status(phy)&&phy->link&&phy->speed==SPEED_2500&&
		phy->interface==PHY_INTERFACE_MODE_2500BASEX&&
		t->mmd[0][1][0x72]==0x55aa&&t->mmd[1][1][0x72]==0xa955,
		"resolved 2.5G releases only the SerDes FIFO at the next MDIO address");
	unsigned fifo=t->fifo_samples;
	tc_check(t,!phy->drv->read_status(phy)&&t->fifo_samples==fifo,
		"stable up status does not sample or rewrite the SerDes FIFO");
	t->c22[0x11]=BIT(11)|BIT(13)|(2U<<7);
	tc_check(t,!phy->drv->read_status(phy)&&phy->speed==SPEED_1000&&
		phy->interface==PHY_INTERFACE_MODE_SGMII&&t->fifo_samples==fifo,
		"gigabit returns to SGMII without repeating the link-change FIFO operation");
	t->c22[MII_BMSR]&=~BMSR_LSTATUS;
	tc_check(t,!phy->drv->read_status(phy)&&!phy->link&&
		t->mmd[0][1][0x72]==0x55aa&&t->mmd[1][1][0x72]==0xa155,
		"link down asserts only the next-address FIFO and preserves unrelated bits");
	t->c22[MII_STAT1000]=BIT(15);
	t->seed_debug=0xa5fe;
	tc_check(t,!phy->drv->read_status(phy)&&t->seed_debug==0xa5fc,
		"master-slave fault disables only seed enable and preserves configured seed bits");
	t->c22[MII_STAT1000]=0;
	for(unsigned write=0;write<2;write++){
		phy->link=true;
		t->fault_addr=29;t->fault_devad=1;t->fault_reg=0x9072;t->fault_write=write;
		t->mmd[1][1][0x72]=0xa955;
		tc_check(t,phy->drv->read_status(phy)==-EIO&&phy->link,
			"SerDes transition read/write failures propagate and retain the pending link change");
	}
	phy->link=false;
	t->fault_addr=-1;
	t->fault=true;
	tc_check(t,phy->drv->read_status(phy)==-EIO,"PHY read failures propagate");
	t->fault=false;
	tc_forced_test(t,phy);
	r=tc_worker_test(t,phy,netdev);
	if(r)goto out;
	r=t->failed?EIO:0;
out:
	if(phy){
		int cleanup=phy_disconnect(phy);
		if(!cleanup)cleanup=phy_device_free(phy);
		if(cleanup)return cleanup;
	}
	if(netdev&&netdev->registered){
		int cleanup=netdev_unregister(netdev);
		if(cleanup)return cleanup;
	}
	if(netdev)netdev_put(netdev);
	if(bus)mdiobus_free(bus);
	if(t){log_info("QCA808x self-test: %u checks, %u failures",t->checks,t->failed);free(t);}
	return r;
}

REGISTER_DRIVER_SELFTEST(tc956x_mac,"tc956x-mac","TC956x DMA, SerDes and PHY link transitions",
	tc956x_mac_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qca808x,"qca808x","QCA808x probe, forced modes, FIFO and link recovery",
	qca808x_selftest,SELFTEST_DEFAULT);

static bool tc_unbind_enabled;
REGISTER_CMDLINE(tc956x_mac_unbind){
	.key="tc956x_mac_unbind_test",.type=cmd_cb_bool,
	.target.boolean=&tc_unbind_enabled,.val_len=sizeof(tc_unbind_enabled),
};

static int tc956x_mac_unbind_selftest(void){
	device_snapshot*snapshot;
	device*target=NULL;
	struct tc956x_mac*mac;
	device*dma;
	int r;
	if(!tc_unbind_enabled)return ENODEV;
	snapshot=device_snapshot_take();
	if(!snapshot)return errno?errno:ENOMEM;
	for(size_t i=0;i<device_snapshot_count(snapshot);i++){
		device*dev=device_snapshot_at(snapshot,i);
		if(dev->driver&&!strcmp(dev->driver->id,"tc956x-mac")&&
		   dev->status==DEVICE_STARTED){target=dev;break;}
	}
	device_snapshot_release(snapshot);
	if(!target)return ENODEV;
	mac=target->data;
	dma=mac->res->dma_dev;
	if(!mac->priv.opened||!mac->lease.function||!dma_device_has_mappings(dma))return EIO;
	dev_info(target,"testing MAC unbind with active DMA mappings");
	if((r=driver_call_remove(target))!=0)return r;
	if(target->status!=DEVICE_STOPPED||mac->priv.initialized||mac->lease.function||
	   mac->pcs||mac->pcs_map||mac->phy_reset||dma_device_has_mappings(dma))return EIO;
	dev_info(target,"MAC unbound; DMA mappings, workers, PHY and child lease released");
	return 0;
}

REGISTER_DRIVER_SELFTEST(tc956x_mac_unbind,"tc956x-mac-unbind","TC956x physical MAC unbind",
	tc956x_mac_unbind_selftest,SELFTEST_ALLOW_ENODEV);
