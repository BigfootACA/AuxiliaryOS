/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel 8254x reset, NVM and MDIO support. */

#define TAG "e1000"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/kernel.h>
#include<kernel/ethernet.h>
#include<platform.h>
#include"e1000.h"

#define E1000_NVM_CHECKSUM_REG 0x3fU
#define E1000_NVM_SUM          0xbabaU
#define E1000_NVM_READ_OPCODE  0x6U
#define E1000_SPI_READ_OPCODE  0x03U
#define E1000_PHY_PREAMBLE     UINT32_MAX
#define E1000_PHY_SOF          0x1U
#define E1000_PHY_OP_READ      0x2U
#define E1000_PHY_OP_WRITE     0x1U
#define E1000_PHY_TURNAROUND   0x2U

int e1000_identify(e1000_adapter*a,uintptr_t type){
	uint32_t eecd,status;
	if(unlikely(!a||type>E1000_MAC_CE4100))RET(EINVAL);
	a->mac_type=(e1000_mac_type)type;
	if(a->mac_type==E1000_MAC_82542&&a->pdev->revision!=2&&
	   a->pdev->revision!=3)RET(ENODEV);
	status=e1000_read(a,E1000_STATUS);
	if(a->mac_type==E1000_MAC_82542)a->media_type=E1000_MEDIA_FIBER;
	else if(a->pdev->device==E1000_DEV_ID_82545GM_SERDES||
	        a->pdev->device==E1000_DEV_ID_82546GB_SERDES)
		a->media_type=E1000_MEDIA_SERDES;
	else a->media_type=status&E1000_STATUS_TBIMODE?
		E1000_MEDIA_FIBER:E1000_MEDIA_COPPER;
	eecd=e1000_read(a,E1000_EECD);
	if(a->mac_type<=E1000_MAC_82544){
		a->nvm_type=E1000_NVM_MICROWIRE;
		a->nvm_address_bits=6,a->nvm_word_size=64,a->nvm_delay_us=50;
	}else if(a->mac_type==E1000_MAC_82541||
	         a->mac_type==E1000_MAC_82541_REV2||
	         a->mac_type==E1000_MAC_82547||
	         a->mac_type==E1000_MAC_82547_REV2){
		if(eecd&E1000_EECD_TYPE){
			a->nvm_type=E1000_NVM_SPI;
			a->nvm_address_bits=eecd&E1000_EECD_ADDR_BITS?16:8;
			a->nvm_word_size=64,a->nvm_delay_us=1;
		}else{
			a->nvm_type=E1000_NVM_MICROWIRE;
			a->nvm_address_bits=eecd&E1000_EECD_ADDR_BITS?8:6;
			a->nvm_word_size=1U<<a->nvm_address_bits,a->nvm_delay_us=50;
		}
	}else if(a->mac_type==E1000_MAC_CE4100){
		a->nvm_type=E1000_NVM_NONE;
	}else{
		a->nvm_type=E1000_NVM_MICROWIRE;
		a->nvm_address_bits=eecd&E1000_EECD_SIZE?8:6;
		a->nvm_word_size=1U<<a->nvm_address_bits,a->nvm_delay_us=50;
	}
	return 0;
}

int e1000_reset(e1000_adapter*a){
	uint32_t ctrl;
	if(unlikely(!a))RET(EINVAL);
	e1000_write(a,E1000_IMC,UINT32_MAX);
	e1000_write(a,E1000_RCTL,0);
	e1000_write(a,E1000_TCTL,E1000_TCTL_PSP);
	e1000_flush(a);
	usleep(10000);
	ctrl=e1000_read(a,E1000_CTRL);
	e1000_write(a,E1000_CTRL,ctrl|E1000_CTRL_RST);
	e1000_flush(a);
	for(unsigned i=0;i<2000;i++){
		if(!(e1000_read(a,E1000_CTRL)&E1000_CTRL_RST))break;
		if(i==1999)RET(ETIMEDOUT);
		usleep(10);
	}
	usleep(5000);
	e1000_write(a,E1000_IMC,UINT32_MAX);
	(void)e1000_read(a,E1000_ICR);
	return 0;
}

static int e1000_nvm_acquire(e1000_adapter*a,uint32_t*value){
	uint32_t eecd=e1000_read(a,E1000_EECD);
	if(a->mac_type>E1000_MAC_82544&&a->mac_type!=E1000_MAC_CE4100){
		e1000_write(a,E1000_EECD,eecd|E1000_EECD_REQ);
		for(unsigned i=0;i<1000;i++){
			eecd=e1000_read(a,E1000_EECD);
			if(eecd&E1000_EECD_GNT)break;
			if(i==999){
				e1000_write(a,E1000_EECD,eecd&~E1000_EECD_REQ);
				RET(EBUSY);
			}
			usleep(5);
		}
	}
	if(a->nvm_type==E1000_NVM_MICROWIRE){
		eecd&=~(E1000_EECD_DI|E1000_EECD_SK);
		eecd|=E1000_EECD_CS;
	}else eecd&=~(E1000_EECD_CS|E1000_EECD_SK);
	e1000_write(a,E1000_EECD,eecd);
	e1000_flush(a);
	usleep(a->nvm_delay_us);
	*value=eecd;
	return 0;
}

static void e1000_nvm_release(e1000_adapter*a,uint32_t eecd){
	if(a->nvm_type==E1000_NVM_SPI)eecd|=E1000_EECD_CS;
	else eecd&=~(E1000_EECD_CS|E1000_EECD_DI);
	eecd&=~E1000_EECD_SK;
	e1000_write(a,E1000_EECD,eecd);
	e1000_flush(a);
	usleep(a->nvm_delay_us);
	eecd&=~E1000_EECD_REQ;
	e1000_write(a,E1000_EECD,eecd);
}

static void e1000_nvm_clock(e1000_adapter*a,uint32_t*eecd,bool high){
	if(high)*eecd|=E1000_EECD_SK;
	else *eecd&=~E1000_EECD_SK;
	e1000_write(a,E1000_EECD,*eecd);
	e1000_flush(a);
	usleep(a->nvm_delay_us);
}

static void e1000_nvm_shift_out(
	e1000_adapter*a,uint32_t*eecd,uint32_t data,unsigned count
){
	for(uint32_t mask=BIT(count-1);mask;mask>>=1){
		if(data&mask)*eecd|=E1000_EECD_DI;
		else *eecd&=~E1000_EECD_DI;
		e1000_write(a,E1000_EECD,*eecd);
		e1000_flush(a);
		usleep(a->nvm_delay_us);
		e1000_nvm_clock(a,eecd,true);
		e1000_nvm_clock(a,eecd,false);
	}
	*eecd&=~E1000_EECD_DI;
}

static uint16_t e1000_nvm_shift_in(
	e1000_adapter*a,uint32_t*eecd,unsigned count
){
	uint16_t data=0;
	*eecd&=~E1000_EECD_DI;
	for(unsigned i=0;i<count;i++){
		data<<=1;
		e1000_nvm_clock(a,eecd,true);
		if(e1000_read(a,E1000_EECD)&E1000_EECD_DO)data|=1;
		e1000_nvm_clock(a,eecd,false);
	}
	return data;
}

static int e1000_nvm_read_eerd(e1000_adapter*a,unsigned offset,uint16_t*value){
	uint32_t command;
	if(a->mac_type<E1000_MAC_82540||a->mac_type==E1000_MAC_CE4100)
		RET(ENOTSUP);
	command=(offset<<E1000_EERD_ADDR_SHIFT)|E1000_EERD_START;
	e1000_write(a,E1000_EERD,command);
	for(unsigned i=0;i<1000;i++){
		command=e1000_read(a,E1000_EERD);
		if(command&E1000_EERD_DONE){
			*value=(uint16_t)(command>>E1000_EERD_DATA_SHIFT);
			return 0;
		}
		usleep(5);
	}
	RET(ETIMEDOUT);
}

static int e1000_nvm_read_bitbang(
	e1000_adapter*a,unsigned offset,uint16_t*value
){
	uint32_t eecd;
	uint16_t raw;
	int r;
	if(a->nvm_type==E1000_NVM_NONE)RET(ENOTSUP);
	if((r=e1000_nvm_acquire(a,&eecd))!=0)return r;
	if(a->nvm_type==E1000_NVM_MICROWIRE){
		e1000_nvm_shift_out(a,&eecd,E1000_NVM_READ_OPCODE,3);
		e1000_nvm_shift_out(a,&eecd,offset,a->nvm_address_bits);
		raw=e1000_nvm_shift_in(a,&eecd,16);
	}else{
		e1000_nvm_shift_out(a,&eecd,E1000_SPI_READ_OPCODE,8);
		e1000_nvm_shift_out(a,&eecd,offset*2U,a->nvm_address_bits);
		raw=e1000_nvm_shift_in(a,&eecd,16);
		raw=(uint16_t)((raw>>8)|(raw<<8));
	}
	e1000_nvm_release(a,eecd);
	*value=raw;
	return 0;
}

static int e1000_nvm_read(e1000_adapter*a,unsigned offset,uint16_t*value){
	int r;
	if(unlikely(!value||offset>=a->nvm_word_size))RET(EINVAL);
	if((r=e1000_nvm_read_eerd(a,offset,value))==0)return 0;
	return e1000_nvm_read_bitbang(a,offset,value);
}

int e1000_read_mac(e1000_adapter*a,uint8_t address[6]){
	uint16_t word,words[3];
	uint32_t low,high;
	uint16_t sum=0;
	bool nvm_mac=a->nvm_type!=E1000_NVM_NONE;
	if(nvm_mac)for(unsigned i=0;i<3;i++)if(e1000_nvm_read(a,i,&words[i])!=0){
		nvm_mac=false;
		break;
	}
	if(nvm_mac){
		for(unsigned i=0;i<3;i++){
			address[i*2]=(uint8_t)words[i];
			address[i*2+1]=(uint8_t)(words[i]>>8);
		}
		if((a->mac_type==E1000_MAC_82546||
		    a->mac_type==E1000_MAC_82546_REV3)&&
		   (e1000_read(a,E1000_STATUS)&E1000_STATUS_FUNC_1))address[5]^=1;
	}
	if(!nvm_mac||!ethernet_address_valid(address)){
		low=e1000_read(a,E1000_RAL),high=e1000_read(a,E1000_RAH);
		address[0]=(uint8_t)low,address[1]=(uint8_t)(low>>8);
		address[2]=(uint8_t)(low>>16),address[3]=(uint8_t)(low>>24);
		address[4]=(uint8_t)high,address[5]=(uint8_t)(high>>8);
		if(!(high&E1000_RAH_AV))RET(EADDRNOTAVAIL);
	}
	if(!ethernet_address_valid(address))RET(EADDRNOTAVAIL);
	if(a->nvm_type!=E1000_NVM_NONE){
		for(unsigned i=0;i<=E1000_NVM_CHECKSUM_REG;i++){
			if(e1000_nvm_read(a,i,&word)!=0){sum=0;break;}
			sum=(uint16_t)(sum+word);
		}
		if(sum&&sum!=E1000_NVM_SUM)RET(EILSEQ);
	}
	return 0;
}

void e1000_program_mac(e1000_adapter*a,const uint8_t address[6]){
	uint32_t low=(uint32_t)address[0]|((uint32_t)address[1]<<8)|
		((uint32_t)address[2]<<16)|((uint32_t)address[3]<<24);
	uint32_t high=(uint32_t)address[4]|((uint32_t)address[5]<<8)|E1000_RAH_AV;
	e1000_write(a,E1000_RAL,low);
	e1000_write(a,E1000_RAH,high);
	for(unsigned i=1;i<16;i++){
		e1000_write(a,E1000_RAL+i*8U,0);
		e1000_write(a,E1000_RAH+i*8U,0);
	}
	for(unsigned i=0;i<128;i++)e1000_write(a,E1000_MTA+i*4U,0);
	e1000_flush(a);
}

static void e1000_mdi_clock(e1000_adapter*a,uint32_t*ctrl,bool high){
	if(high)*ctrl|=E1000_CTRL_MDC;
	else *ctrl&=~E1000_CTRL_MDC;
	e1000_write(a,E1000_CTRL,*ctrl);
	e1000_flush(a);
	usleep(10);
}

static void e1000_mdi_shift_out(
	e1000_adapter*a,uint32_t data,unsigned count
){
	uint32_t ctrl=e1000_read(a,E1000_CTRL)|
		E1000_CTRL_MDIO_DIR|E1000_CTRL_MDC_DIR;
	for(uint32_t mask=BIT(count-1);mask;mask>>=1){
		if(data&mask)ctrl|=E1000_CTRL_MDIO;
		else ctrl&=~E1000_CTRL_MDIO;
		e1000_write(a,E1000_CTRL,ctrl);
		e1000_flush(a);
		usleep(10);
		e1000_mdi_clock(a,&ctrl,true);
		e1000_mdi_clock(a,&ctrl,false);
	}
}

static uint16_t e1000_mdi_shift_in(e1000_adapter*a){
	uint32_t ctrl=e1000_read(a,E1000_CTRL)&
		~(E1000_CTRL_MDIO_DIR|E1000_CTRL_MDIO);
	uint16_t value=0;
	e1000_write(a,E1000_CTRL,ctrl);
	e1000_mdi_clock(a,&ctrl,true);
	e1000_mdi_clock(a,&ctrl,false);
	for(unsigned i=0;i<16;i++){
		value<<=1;
		e1000_mdi_clock(a,&ctrl,true);
		if(e1000_read(a,E1000_CTRL)&E1000_CTRL_MDIO)value|=1;
		e1000_mdi_clock(a,&ctrl,false);
	}
	e1000_mdi_clock(a,&ctrl,true);
	e1000_mdi_clock(a,&ctrl,false);
	return value;
}

int e1000_mdio_read(
	e1000_adapter*a,unsigned phy,unsigned reg,uint16_t*value
){
	uint32_t command;
	if(unlikely(!a||!value||phy>=32||reg>=32))RET(EINVAL);
	if(a->mac_type==E1000_MAC_CE4100)RET(ENOTSUP);
	if(a->mac_type>E1000_MAC_82543){
		command=(reg<<E1000_MDIC_REG_SHIFT)|(phy<<E1000_MDIC_PHY_SHIFT)|
			E1000_MDIC_OP_READ;
		e1000_write(a,E1000_MDIC,command);
		for(unsigned i=0;i<641;i++){
			usleep(5);
			command=e1000_read(a,E1000_MDIC);
			if(command&E1000_MDIC_READY)break;
		}
		if(!(command&E1000_MDIC_READY))RET(ETIMEDOUT);
		if(command&E1000_MDIC_ERROR)RET(EIO);
		*value=(uint16_t)command;
		return 0;
	}
	e1000_mdi_shift_out(a,E1000_PHY_PREAMBLE,32);
	command=reg|(phy<<5)|(E1000_PHY_OP_READ<<10)|(E1000_PHY_SOF<<12);
	e1000_mdi_shift_out(a,command,14);
	*value=e1000_mdi_shift_in(a);
	return 0;
}

int e1000_mdio_write(
	e1000_adapter*a,unsigned phy,unsigned reg,uint16_t value
){
	uint32_t command;
	if(unlikely(!a||phy>=32||reg>=32))RET(EINVAL);
	if(a->mac_type==E1000_MAC_CE4100)RET(ENOTSUP);
	if(a->mac_type>E1000_MAC_82543){
		command=value|(reg<<E1000_MDIC_REG_SHIFT)|
			(phy<<E1000_MDIC_PHY_SHIFT)|E1000_MDIC_OP_WRITE;
		e1000_write(a,E1000_MDIC,command);
		for(unsigned i=0;i<641;i++){
			usleep(5);
			command=e1000_read(a,E1000_MDIC);
			if(command&E1000_MDIC_READY)break;
		}
		if(!(command&E1000_MDIC_READY))RET(ETIMEDOUT);
		return command&E1000_MDIC_ERROR?EIO:0;
	}
	e1000_mdi_shift_out(a,E1000_PHY_PREAMBLE,32);
	command=(E1000_PHY_TURNAROUND|(reg<<2)|(phy<<7)|
		(E1000_PHY_OP_WRITE<<12)|(E1000_PHY_SOF<<14));
	command=(command<<16)|value;
	e1000_mdi_shift_out(a,command,32);
	return 0;
}

void e1000_setup_link(e1000_adapter*a){
	uint32_t ctrl=e1000_read(a,E1000_CTRL);
	ctrl&=~(E1000_CTRL_LRST|E1000_CTRL_RFCE|E1000_CTRL_TFCE);
	if(a->media_type==E1000_MEDIA_COPPER)ctrl|=E1000_CTRL_ASDE|E1000_CTRL_SLU;
	else e1000_write(a,E1000_TXCW,
		E1000_TXCW_ANE|E1000_TXCW_FD|E1000_TXCW_PAUSE_MASK);
	e1000_write(a,E1000_CTRL,ctrl);
	e1000_flush(a);
}
