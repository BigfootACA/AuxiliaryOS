#include "spinand-private.h"
#include<errno.h>

static bool spinand_micron_has_cont_read(const spinand_chip*chip){
	uint8_t id;
	if(!chip||chip->manufacturer!=0x2cU||!chip->id_len)return false;
	id=chip->id[0];
	return id==0x34U||id==0x35U||id==0x46U||id==0x47U;
}

static bool spinand_macronix_has_cont_read(const spinand_chip*chip){
	uint16_t id;
	if(!chip||chip->manufacturer!=0xc2U||chip->id_len!=2)return false;
	id=((uint16_t)chip->id[0]<<8)|chip->id[1];
	return id==0x2603U||id==0x3703U||id==0xb703U||id==0xa603U||id==0xa201U||id==0x9603U||id==0x9201U;
}

static bool spinand_gigadevice_gm9(const spinand_chip*chip){
	return chip&&chip->manufacturer==0xc8U&&chip->id_len==2&&(chip->id[0]==0x91U||chip->id[0]==0x81U)&&chip->id[1]==0x01U;
}

int spinand_init_target(spinand_data*d,unsigned target){
	uint8_t cfg,lock;
	CHKRET(spinand_select_target(d,target));
	CHKRET(spinand_get_feature(d,SPINAND_REG_BLOCK_LOCK,&lock));
	CHKRET(spinand_get_feature(d,SPINAND_REG_CFG,&cfg));
	d->saved_lock[target]=lock;
	d->saved_cfg[target]=cfg;
	d->state_saved[target]=true;
	/* SkyHigh requires Config_Protect_En before any block-lock update. */
	if(d->chip->manufacturer==0x01U)
		CHKRET(spinand_set_feature(d,SPINAND_REG_BLOCK_LOCK,BIT(1)));
	CHKRET(spinand_set_feature(d,SPINAND_REG_BLOCK_LOCK,0));
	/* Winbond parts require buffer-read mode for independent OOB accesses. */
	if(d->chip->manufacturer==0xefU)cfg|=BIT(3);
	if(spinand_micron_has_cont_read(d->chip))cfg&=~BIT(0);
	if(spinand_macronix_has_cont_read(d->chip))cfg&=~BIT(2);
	if(spinand_gigadevice_gm9(d->chip))cfg|=BIT(3);
	return spinand_set_feature(d,SPINAND_REG_CFG,cfg|SPINAND_CFG_ECC_ENABLE);
}

int spinand_restore_targets(spinand_data*d){
	int r,first=0;
	if(!d||!d->chip)return 0;
	for(unsigned target=0;target<d->chip->targets;target++){
		int target_error=0;
		if(!d->state_saved[target])continue;
		r=spinand_select_target(d,target);
		if(r){
			if(!first)first=r;
			continue;
		}
		r=spinand_set_feature(d,SPINAND_REG_CFG,d->saved_cfg[target]);
		if(r){
			target_error=r;
			if(!first)first=r;
		}
		if(d->chip->manufacturer==0x01U){
			r=spinand_set_feature(d,SPINAND_REG_BLOCK_LOCK,BIT(1));
			if(r){
				if(!target_error)target_error=r;
				if(!first)first=r;
			}
		}
		r=spinand_set_feature(d,SPINAND_REG_BLOCK_LOCK,d->saved_lock[target]);
		if(r){
			if(!target_error)target_error=r;
			if(!first)first=r;
		}
		if(!target_error)d->state_saved[target]=false;
	}
	r=spinand_select_target(d,0);
	if(r&&!first)first=r;
	return first;
}
