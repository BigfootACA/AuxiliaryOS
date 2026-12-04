/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/ext_scsi_pass_thru.h>
#include<efi/protocols/nvm_express_pass_thru.h>

static const efi_guid block_guid=EFI_BLOCK_IO_PROTOCOL_GUID;
static const efi_guid scsi_guid=EFI_EXT_SCSI_PASS_THRU_PROTOCOL_GUID;
static const efi_guid nvme_guid=EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID;
static uint8_t inquiry[36];
static uint8_t inquiry_large[255];
static uint8_t identify[4096];
static uint8_t scsi_read_buffer[128U*1024U];
static uintn_t scsi_failure_status;
static unsigned scsi_partitions,nvme_partitions;

static void output_status(efi_system_table*system,efi_status status){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[20]={L' ',L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[3+i]=digits[(status>>(60U-i*4U))&15U];
	text[19]=0;
	(void)system->con_stdout->output_string(system->con_stdout,text);
}

static bool check(bool value){
	return value;
}

static void output_uint(efi_system_table*system,unsigned value){
	char16 text[12];
	unsigned index=sizeof(text)/sizeof(text[0]);
	text[--index]=0;
	do text[--index]=(char16)(L'0'+value%10),value/=10; while(value);
	(void)system->con_stdout->output_string(system->con_stdout,text+index);
}

static void output_partition_count(
	efi_system_table*system,char16*name,unsigned count
){
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI storage pass-through ");
	(void)system->con_stdout->output_string(system->con_stdout,name);
	(void)system->con_stdout->output_string(system->con_stdout,L" partitions checked: ");
	output_uint(system,count);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
}

static efi_status partition_probe(
	efi_boot_services*boot,const efi_guid*guid,unsigned*checked
){
	efi_handle*handles=NULL;
	uintn_t count=0;
	unsigned partitions=0;
	if(checked)*checked=0;
	efi_status status=boot->locate_handle_buffer(search_by_protocol,&block_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS)return status;
	if(!count)return EFI_SUCCESS;
	for(uintn_t i=0;i<count;i++){
		efi_block_io*block=NULL;
		status=boot->handle_proto(handles[i],&block_guid,(void**)&block);
		if(status!=EFI_SUCCESS||!block||!block->media){
			(void)boot->free_pool(handles);
			return EFI_COMPROMISED_DATA;
		}
		if(!block->media->logical_partition)continue;
		partitions++;
		void*protocol=NULL;
		status=boot->handle_proto(handles[i],guid,&protocol);
		if(status!=EFI_UNSUPPORTED){
			(void)boot->free_pool(handles);
			return EFI_SECURITY_VIOLATION;
		}
	}
	(void)boot->free_pool(handles);
	if(checked)*checked=partitions;
	return EFI_SUCCESS;
}

static efi_status scsi_probe(efi_boot_services*boot){
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=partition_probe(boot,&scsi_guid,&scsi_partitions);
	if(status!=EFI_SUCCESS)return status;
	status=boot->locate_handle_buffer(search_by_protocol,&scsi_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS||!count)return EFI_NOT_FOUND;
	bool found=false;
	efi_status failure=EFI_SUCCESS;
	for(uintn_t i=0;i<count;i++){
		efi_ext_scsi_pass_thru*protocol=NULL;
		status=boot->handle_proto(handles[i],&scsi_guid,(void**)&protocol);
		if(status!=EFI_SUCCESS||!protocol||!protocol->pass_thru||!protocol->get_next_target_lun){
			failure=EFI_COMPROMISED_DATA;
			continue;
		}
		efi_block_io*block=NULL;
		status=boot->handle_proto(handles[i],&block_guid,(void**)&block);
		if(status!=EFI_SUCCESS||!block||!block->media){
			failure=EFI_COMPROMISED_DATA;
			continue;
		}
		if(block->media->logical_partition){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		uint8_t target_buffer[EFI_EXT_SCSI_TARGET_BYTES];
		for(size_t j=0;j<sizeof(target_buffer);j++)target_buffer[j]=0xff;
		uint8_t*target=target_buffer;
		uint64_t lun=0;
		status=protocol->get_next_target_lun(protocol,&target,&lun);
		if(status!=EFI_SUCCESS){failure=status;continue;}
		uint8_t cdb[6]={0x12,0,0,0,sizeof(inquiry),0};
		efi_ext_scsi_request_packet packet={
			.timeout=1,.in_data_buffer=inquiry,.cdb=cdb,.in_transfer_length=sizeof(inquiry),
			.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(status!=EFI_SUCCESS){failure=status;continue;}
		if(packet.host_adapter_status||packet.target_status||
			packet.in_transfer_length!=sizeof(inquiry)||inquiry[0]==0x1fU){
			failure=EFI_COMPROMISED_DATA;
			continue;
		}
		uint8_t short_cdb[6]={0x12,0,0,0,sizeof(inquiry_large),0};
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry_large,.in_transfer_length=sizeof(inquiry_large),
			.cdb=short_cdb,.cdb_length=sizeof(short_cdb),
			.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(status!=EFI_SUCCESS||packet.host_adapter_status||packet.target_status||
			packet.in_transfer_length==0||
			packet.in_transfer_length>sizeof(inquiry_large)||
			inquiry_large[0]==0x1fU){
			failure=status?:EFI_COMPROMISED_DATA;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.timeout=UINT64_MAX,.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),
			.cdb=cdb,.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(status!=EFI_SUCCESS||packet.in_transfer_length!=sizeof(inquiry)){
			failure=status?:EFI_COMPROMISED_DATA;
			continue;
		}
		packet.timeout=0;
		if(protocol->pass_thru(protocol,target,lun,&packet,(efi_event)(uintn_t)1)!=EFI_SUCCESS||
			packet.in_transfer_length!=sizeof(inquiry)){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),.cdb=cdb,
			.cdb_length=17,.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet.cdb_length=0;
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		uint8_t sense[108]={0};
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.sense_data=sense,.in_transfer_length=sizeof(inquiry),
			.cdb=cdb,.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
			.sense_data_length=sizeof(sense),
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_SUCCESS||
			packet.sense_data_length>32U){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),.cdb=cdb,
			.cdb_length=sizeof(cdb),.data_direction=3,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),.cdb=cdb,
			.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		packet.cdb=NULL;
		scsi_failure_status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet.cdb=cdb;
		packet.cdb=(void*)(uintn_t)UINT64_MAX;
		scsi_failure_status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet.cdb=cdb;
		packet.in_data_buffer=NULL;
		scsi_failure_status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet.in_data_buffer=inquiry;
		uint8_t bad_target[EFI_EXT_SCSI_TARGET_BYTES];
		for(size_t j=0;j<sizeof(bad_target);j++)bad_target[j]=target_buffer[j];
		bad_target[0]^=1U;
		scsi_failure_status=protocol->pass_thru(protocol,bad_target,lun,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		scsi_failure_status=protocol->pass_thru(protocol,target,lun+1U,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		uint8_t edge_cdb[10]={0x28,0,0xff,0xff,0xff,0xff,0,0,1,0};
		uint8_t edge_buffer[512];
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=edge_buffer,.in_transfer_length=sizeof(edge_buffer),.cdb=edge_cdb,
			.cdb_length=sizeof(edge_cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		scsi_failure_status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(scsi_failure_status!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		uint32_t length=0;
		for(size_t j=8;j<36;j++)length|=inquiry[j];
		if(!length){failure=EFI_COMPROMISED_DATA;continue;}
		uint8_t write_cdb[10]={0x2a,0,0,0,0,0,0,0,1,0};
		packet=(efi_ext_scsi_request_packet){
			.out_data_buffer=inquiry,.out_transfer_length=1,.cdb=write_cdb,
			.cdb_length=sizeof(write_cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_WRITE,
		};
		status=protocol->pass_thru(protocol,target,lun,&packet,NULL);
		if(status!=EFI_WRITE_PROTECTED){failure=status;continue;}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),.cdb=write_cdb,
			.cdb_length=sizeof(write_cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_WRITE_PROTECTED){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		static const struct{
			uint8_t opcode,length;
			efi_status status;
		}rejected_scsi[]={
			{0x08,6,EFI_UNSUPPORTED}, {0x0a,6,EFI_WRITE_PROTECTED},
			{0x2a,10,EFI_WRITE_PROTECTED},
			{0xa8,12,EFI_UNSUPPORTED}, {0xaa,12,EFI_WRITE_PROTECTED},
			{0x8a,16,EFI_WRITE_PROTECTED},
			{0x41,10,EFI_WRITE_PROTECTED}, {0x93,16,EFI_WRITE_PROTECTED},
			{0x42,10,EFI_WRITE_PROTECTED}, {0x04,6,EFI_WRITE_PROTECTED},
			{0x15,6,EFI_WRITE_PROTECTED}, {0x55,10,EFI_WRITE_PROTECTED},
			{0xa1,12,EFI_WRITE_PROTECTED}, {0x85,16,EFI_WRITE_PROTECTED},
			{0xc0,16,EFI_UNSUPPORTED},
		};
		bool opcode_matrix_ok=true;
		for(unsigned read_index=0;read_index<2;read_index++){
			uint8_t read_cdb[16]={0};
			unsigned cdb_length=read_index?16U:10U;
			uint32_t block_size=block->media->block_size;
			read_cdb[0]=read_index?0x88:0x28;
			read_cdb[read_index?13:8]=1;
			if(!block_size||block_size>sizeof(scsi_read_buffer)){
				opcode_matrix_ok=false;
				break;
			}
			packet=(efi_ext_scsi_request_packet){
				.in_data_buffer=scsi_read_buffer,.in_transfer_length=block_size,
				.cdb=read_cdb,.cdb_length=cdb_length,
				.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
			};
			if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_SUCCESS||
				packet.in_transfer_length!=block_size){
				opcode_matrix_ok=false;
				break;
			}
		}
		for(size_t j=0;j<sizeof(rejected_scsi)/sizeof(rejected_scsi[0]);j++){
			if(!opcode_matrix_ok)break;
			uint8_t denied_cdb[16]={rejected_scsi[j].opcode};
			bool write=rejected_scsi[j].status==EFI_WRITE_PROTECTED;
			packet=(efi_ext_scsi_request_packet){
				.out_data_buffer=write?inquiry:NULL,
				.out_transfer_length=write?1U:0U,
				.cdb=denied_cdb,.cdb_length=rejected_scsi[j].length,
				.data_direction=write?EFI_EXT_SCSI_DATA_DIRECTION_WRITE:
					EFI_EXT_SCSI_DATA_DIRECTION_READ,
			};
			if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=rejected_scsi[j].status){
				opcode_matrix_ok=false;
				break;
			}
		}
		if(!opcode_matrix_ok){failure=EFI_SECURITY_VIOLATION;continue;}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=sizeof(inquiry),.cdb=cdb,
			.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_WRITE,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_UNSUPPORTED){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=(void*)(uintn_t)UINT64_MAX,.in_transfer_length=sizeof(inquiry),
			.cdb=cdb,.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_INVALID_PARAMETER){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet=(efi_ext_scsi_request_packet){
			.in_data_buffer=inquiry,.in_transfer_length=128U*1024U+1U,.cdb=cdb,
			.cdb_length=sizeof(cdb),.data_direction=EFI_EXT_SCSI_DATA_DIRECTION_READ,
		};
		if(protocol->pass_thru(protocol,target,lun,&packet,NULL)!=EFI_BAD_BUFFER_SIZE||
			packet.in_transfer_length!=128U*1024U){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		found=true;
	}
	(void)boot->free_pool(handles);
	return check(found&&failure==EFI_SUCCESS)?EFI_SUCCESS:failure?:EFI_DEVICE_ERROR;
}

static efi_status nvme_probe(efi_boot_services*boot){
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=partition_probe(boot,&nvme_guid,&nvme_partitions);
	if(status!=EFI_SUCCESS)return status;
	status=boot->locate_handle_buffer(search_by_protocol,&nvme_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS||!count)return EFI_NOT_FOUND;
	bool found=false;
	efi_status failure=EFI_SUCCESS;
	for(uintn_t i=0;i<count;i++){
		efi_nvm_express_pass_thru*protocol=NULL;
		status=boot->handle_proto(handles[i],&nvme_guid,(void**)&protocol);
		if(status!=EFI_SUCCESS||!protocol||!protocol->pass_thru||!protocol->get_next_namespace){
			(void)boot->free_pool(handles);
			return EFI_COMPROMISED_DATA;
		}
		efi_block_io*block=NULL;
		status=boot->handle_proto(handles[i],&block_guid,(void**)&block);
		if(status!=EFI_SUCCESS||!block||!block->media){
			(void)boot->free_pool(handles);
			return EFI_COMPROMISED_DATA;
		}
		if(block->media->logical_partition){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		uint32_t nsid=UINT32_MAX;
		status=protocol->get_next_namespace(protocol,&nsid);
		if(status!=EFI_SUCCESS||!nsid){failure=status?:EFI_NOT_FOUND;continue;}
		efi_nvm_express_command command={0};
		efi_nvm_express_completion completion={0};
		command.cdw0=0x06;
		command.flags=EFI_NVM_EXPRESS_CDW10_VALID;
		command.cdw10=1;
		efi_nvm_express_packet packet={
			.command_timeout=1,.transfer_buffer=identify,.transfer_length=sizeof(identify),
			.queue_type=EFI_NVM_EXPRESS_ADMIN_QUEUE,
			.nvme_cmd=&command,.nvme_completion=&completion,
		};
		status=protocol->pass_thru(protocol,0,&packet,NULL);
		if(status!=EFI_SUCCESS||packet.transfer_length!=sizeof(identify)||
			!(identify[0]||identify[1])||(completion.dw3>>16&~1U)){
			failure=status!=EFI_SUCCESS?status:EFI_COMPROMISED_DATA;
			continue;
		}
		packet.command_timeout=UINT64_MAX;
		status=protocol->pass_thru(protocol,0,&packet,NULL);
		if(status!=EFI_SUCCESS||packet.transfer_length!=sizeof(identify)){
			failure=status?:EFI_COMPROMISED_DATA;
			continue;
		}
		if(protocol->pass_thru(protocol,0,&packet,(efi_event)(uintn_t)1)!=EFI_SUCCESS||
			packet.transfer_length!=sizeof(identify)){
			failure=EFI_SECURITY_VIOLATION;
			continue;
		}
		packet.transfer_length=4097;
		if(protocol->pass_thru(protocol,0,&packet,NULL)!=EFI_INVALID_PARAMETER){failure=EFI_SECURITY_VIOLATION;continue;}
		packet.transfer_length=sizeof(identify)-1U;
		if(protocol->pass_thru(protocol,0,&packet,NULL)!=EFI_INVALID_PARAMETER){failure=EFI_SECURITY_VIOLATION;continue;}
		packet.transfer_length=sizeof(identify);
		packet.transfer_buffer=(void*)(uintn_t)UINT64_MAX;
		if(protocol->pass_thru(protocol,0,&packet,NULL)!=EFI_INVALID_PARAMETER){failure=EFI_SECURITY_VIOLATION;continue;}
		packet.transfer_buffer=NULL;
		if(protocol->pass_thru(protocol,0,&packet,NULL)!=EFI_INVALID_PARAMETER){failure=EFI_SECURITY_VIOLATION;continue;}
		packet.transfer_buffer=identify;
		command=(efi_nvm_express_command){0};
		command.cdw0=0x06;
		command.flags=EFI_NVM_EXPRESS_CDW10_VALID;
		uint32_t foreign_nsid=nsid==UINT32_MAX?nsid-1U:nsid+1U;
		command.nsid=foreign_nsid;
		command.cdw10=0;
		packet.transfer_length=sizeof(identify);
		if(protocol->pass_thru(protocol,foreign_nsid,&packet,NULL)!=EFI_INVALID_PARAMETER){failure=EFI_SECURITY_VIOLATION;continue;}
		static const struct{
			uint8_t opcode;
			efi_status admin_status,io_status;
		}rejected_nvme[]={
			{0x01,EFI_UNSUPPORTED,EFI_WRITE_PROTECTED},
			{0x08,EFI_UNSUPPORTED,EFI_WRITE_PROTECTED},
			{0x09,EFI_UNSUPPORTED,EFI_WRITE_PROTECTED},
			{0x80,EFI_WRITE_PROTECTED,EFI_UNSUPPORTED},
			{0x11,EFI_UNSUPPORTED,EFI_UNSUPPORTED},
			{0x10,EFI_UNSUPPORTED,EFI_UNSUPPORTED},
			{0x81,EFI_UNSUPPORTED,EFI_UNSUPPORTED},
			{0x0d,EFI_WRITE_PROTECTED,EFI_UNSUPPORTED},
			{0x15,EFI_WRITE_PROTECTED,EFI_UNSUPPORTED},
			{0x7f,EFI_UNSUPPORTED,EFI_UNSUPPORTED},
		};
		bool opcode_matrix_ok=true;
		uint8_t denied_buffer[sizeof(identify)];
		for(size_t j=0;j<sizeof(denied_buffer);j++)denied_buffer[j]=0xa5;
		for(unsigned queue=EFI_NVM_EXPRESS_ADMIN_QUEUE;
			queue<=EFI_NVM_EXPRESS_IO_QUEUE&&opcode_matrix_ok;queue++){
			for(size_t j=0;j<sizeof(rejected_nvme)/sizeof(rejected_nvme[0]);j++){
				command=(efi_nvm_express_command){0};
				command.cdw0=rejected_nvme[j].opcode;
				command.nsid=nsid;
				packet=(efi_nvm_express_packet){
					.command_timeout=1,.transfer_buffer=denied_buffer,
					.transfer_length=sizeof(denied_buffer),
					.metadata_buffer=denied_buffer,.metadata_length=512,
					.queue_type=(uint8_t)queue,.nvme_cmd=&command,
					.nvme_completion=&completion,
				};
				efi_status expected=queue==EFI_NVM_EXPRESS_ADMIN_QUEUE?
					rejected_nvme[j].admin_status:rejected_nvme[j].io_status;
				if(protocol->pass_thru(protocol,nsid,&packet,NULL)!=expected){
					opcode_matrix_ok=false;
					break;
				}
				for(size_t k=0;k<sizeof(denied_buffer);k++)if(denied_buffer[k]!=0xa5){
					opcode_matrix_ok=false;
					break;
				}
				if(!opcode_matrix_ok)break;
			}
		}
		if(!opcode_matrix_ok){failure=EFI_SECURITY_VIOLATION;continue;}
		found=true;
	}
	(void)boot->free_pool(handles);
	return check(found&&failure==EFI_SUCCESS)?EFI_SUCCESS:failure?:EFI_DEVICE_ERROR;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services)return EFI_LOAD_ERROR;
	scsi_failure_status=EFI_SUCCESS;
	efi_status scsi=scsi_probe(system->boot_services);
	if(scsi!=EFI_SUCCESS){
		if(system->con_stdout){
			(void)system->con_stdout->output_string(system->con_stdout,L"EFI SCSI INQUIRY fixture failed status");
			output_status(system,scsi);
			(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
		}
		return EFI_DEVICE_ERROR;
	}
	if(system->con_stdout)output_partition_count(system,L"SCSI",scsi_partitions);
	efi_status nvme=nvme_probe(system->boot_services);
	if(nvme!=EFI_SUCCESS){
		if(system->con_stdout){
			(void)system->con_stdout->output_string(system->con_stdout,L"EFI NVMe Identify fixture failed status");
			output_status(system,nvme);
			(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
		}
		return EFI_DEVICE_ERROR;
	}
	if(system->con_stdout)output_partition_count(system,L"NVMe",nvme_partitions);
	if(system->con_stdout)(void)system->con_stdout->output_string(system->con_stdout,L"EFI storage pass-through probe passed\r\n");
	return EFI_SUCCESS;
}
