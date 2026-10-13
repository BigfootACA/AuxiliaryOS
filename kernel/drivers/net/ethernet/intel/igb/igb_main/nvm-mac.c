#include "igb-main-private.h"

static int igb_nvm_read(igb_adapter*adapter,uint16_t offset,uint16_t*value){
	uint32_t command;
	uint32_t result;
	if(unlikely(!adapter||!value))return EINVAL;
	command=IGB_EERD_START|((uint32_t)offset<<IGB_EERD_ADDR_SHIFT);
	igb_write(adapter,IGB_REG_EERD,command);
	for(unsigned i=0;i<IGB_NVM_POLL_LIMIT;i++){
		result=igb_read(adapter,IGB_REG_EERD);
		if(result&IGB_EERD_DONE){
			*value=(uint16_t)(result>>IGB_EERD_DATA_SHIFT);
			return 0;
		}
		cpu_relax();
	}
	return ETIMEDOUT;
}

static bool igb_read_rar_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	uint32_t low=igb_read(adapter,IGB_REG_RAL(0));
	uint32_t high=igb_read(adapter,IGB_REG_RAH(0));
	mac[0]=(uint8_t)low;
	mac[1]=(uint8_t)(low>>8);
	mac[2]=(uint8_t)(low>>16);
	mac[3]=(uint8_t)(low>>24);
	mac[4]=(uint8_t)high;
	mac[5]=(uint8_t)(high>>8);
	/* RAR0 is populated by NVM auto-read; Linux also trusts its address bytes. */
	return ethernet_address_valid(mac);
}

static bool igb_read_nvm_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	uint16_t word;
	for(unsigned i=0;i<3;i++){
		if(igb_nvm_read(adapter,(uint16_t)i,&word)!=0)return false;
		mac[2*i]=(uint8_t)word;
		mac[2*i+1]=(uint8_t)(word>>8);
	}
	return ethernet_address_valid(mac);
}

static void igb_make_local_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	mac[0]=0x02;
	mac[1]=0x80;
	mac[2]=0x86;
	mac[3]=(uint8_t)(adapter->pdev->device>>8);
	mac[4]=(uint8_t)adapter->pdev->device;
	mac[5]=(uint8_t)((adapter->pdev->bus?adapter->pdev->bus->number:0)^adapter->pdev->devfn);
}

void igb_read_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	if(igb_read_rar_mac(adapter,mac)||igb_read_nvm_mac(adapter,mac))return;
	igb_make_local_mac(adapter,mac);
	log_warn("igb: %s has no valid RAR/NVM MAC; using a local address",adapter->pdev->name);
}

void igb_write_mac(igb_adapter*adapter,const uint8_t mac[ETH_ALEN]){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8)|IGB_RAH_AV;
	igb_write(adapter,IGB_REG_RAL(0),low);
	igb_write(adapter,IGB_REG_RAH(0),high);
	(void)igb_read(adapter,IGB_REG_STATUS);
}
