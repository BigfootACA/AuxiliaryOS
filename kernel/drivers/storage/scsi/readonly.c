/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/storage/scsi-readonly.h>

static uint32_t be32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

bool scsi_readonly_is_write_opcode(uint8_t opcode){
	switch(opcode){
		case 0x04: /* FORMAT UNIT */
		case 0x0a: /* WRITE(6) */
		case 0x15: /* MODE SELECT(6) */
		case 0x2a: /* WRITE(10) */
		case 0x2e: /* WRITE AND VERIFY(10) */
		case 0x3f: /* WRITE LONG(10) */
		case 0x41: /* WRITE SAME(10) */
		case 0x42: /* UNMAP */
		case 0x55: /* MODE SELECT(10) */
		case 0x85: /* ATA PASS-THROUGH(16) */
		case 0x89: /* COMPARE AND WRITE */
		case 0x8a: /* WRITE(16) */
		case 0x8b: /* ORWRITE */
		case 0x8e: /* WRITE AND VERIFY(16) */
		case 0x93: /* WRITE SAME(16) */
		case 0xa1: /* ATA PASS-THROUGH(12) */
		case 0xaa: /* WRITE(12) */
		case 0xae: /* WRITE AND VERIFY(12) */
			return true;
		default:return false;
	}
}

int scsi_readonly_validate(const uint8_t*cdb,size_t cdb_size,unsigned direction,
	size_t bytes,unsigned block_size,uint64_t*lba,uint32_t*blocks){
	uint8_t expected[16]={0};
	size_t size=0,allocation=0;
	uint64_t address=0;
	uint32_t count=0;
	bool read=false;
	if(!cdb||!cdb_size||cdb_size>sizeof(expected)||!lba||!blocks)return EINVAL;
	*lba=0,*blocks=0;
	if(scsi_readonly_is_write_opcode(cdb[0]))return EROFS;
	expected[0]=cdb[0];
	switch(cdb[0]){
		case 0x00:size=6;break;
		case 0x03:size=6;allocation=18;expected[4]=18;break;
		case SCSI_OP_MODE_SENSE_6:
			size=6;
			if(cdb_size!=size||cdb[1]!=0x08U||
				(cdb[2]&0x3fU)!=0x3fU||
				((cdb[2]&0xc0U)!=0x00U&&(cdb[2]&0xc0U)!=0x80U)||
				!cdb[4]||cdb[3]||cdb[5])return ENOTSUP;
			expected[1]=0x08U;expected[2]=cdb[2];expected[4]=cdb[4];
			allocation=cdb[4];
			break;
		case SCSI_OP_MODE_SENSE_10:
			size=10;
			if(cdb_size!=size||cdb[1]!=0x08U||
				(cdb[2]&0x3fU)!=0x3fU||
				((cdb[2]&0xc0U)!=0x00U&&(cdb[2]&0xc0U)!=0x80U)||
				cdb[3]||cdb[4]||cdb[5]||cdb[6]||cdb[9]||
				!(((uint32_t)cdb[7]<<8U)|cdb[8]))return ENOTSUP;
			expected[1]=0x08U;expected[2]=cdb[2];expected[7]=cdb[7];expected[8]=cdb[8];
			allocation=(uint32_t)cdb[7]<<8U|cdb[8];
			break;
		case 0x12:
			size=6;
			if(cdb_size!=size)return ENOTSUP;
			if(!cdb[1])allocation=cdb[4],expected[4]=cdb[4];
			else if(cdb[1]==1&&(cdb[2]==0x80||cdb[2]==0x83))
				allocation=cdb[4],expected[1]=1,expected[2]=cdb[2],expected[4]=cdb[4];
			else return ENOTSUP;
			break;
		case 0x25:size=10;allocation=8;break;
		case 0x9e:size=16;allocation=32;expected[1]=0x10;expected[13]=32;break;
		case 0xa0:
			size=12;allocation=(SCSI_MAX_LUNS+1U)*8U;
			expected[6]=allocation>>24,expected[7]=allocation>>16,expected[8]=allocation>>8,expected[9]=allocation;
			break;
		case 0x28:
			size=10;read=true;
			if(cdb_size!=size)return ENOTSUP;
			memcpy(expected+2,cdb+2,4);memcpy(expected+7,cdb+7,2);
			address=be32(cdb+2),count=(uint32_t)cdb[7]<<8|cdb[8];
			break;
		case 0x88:
			size=16;read=true;
			if(cdb_size!=size)return ENOTSUP;
			memcpy(expected+2,cdb+2,12);
			address=(uint64_t)be32(cdb+2)<<32|be32(cdb+6),count=be32(cdb+10);
			break;
		default:return ENOTSUP;
	}
	if(cdb_size!=size||memcmp(cdb,expected,size))return ENOTSUP;
	if(read){
		if(!count||block_size<512||block_size%512||count>SIZE_MAX/block_size||address>UINT64_MAX-count)return ENOTSUP;
		allocation=(size_t)count*block_size;
	}
	if(bytes!=allocation||direction!=(allocation?SCSI_DATA_FROM_DEVICE:SCSI_DATA_NONE))return ENOTSUP;
	*lba=address,*blocks=count;
	return 0;
}
