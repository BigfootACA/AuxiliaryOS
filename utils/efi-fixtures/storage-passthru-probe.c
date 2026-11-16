/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/ext_scsi_pass_thru.h>
#include<efi/protocols/nvm_express_pass_thru.h>

static const efi_guid scsi_guid=EFI_EXT_SCSI_PASS_THRU_PROTOCOL_GUID;
static const efi_guid nvme_guid=EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID;
static uint8_t inquiry[36];
static uint8_t inquiry_large[255];
static uint8_t identify[4096];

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

static efi_status scsi_probe(efi_boot_services*boot){
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=boot->locate_handle_buffer(search_by_protocol,&scsi_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS||!count)return EFI_NOT_FOUND;
	bool found=false;
	efi_status failure=EFI_DEVICE_ERROR;
	for(uintn_t i=0;i<count;i++){
		efi_ext_scsi_pass_thru*protocol=NULL;
		status=boot->handle_proto(handles[i],&scsi_guid,(void**)&protocol);
		if(status!=EFI_SUCCESS||!protocol||!protocol->pass_thru||!protocol->get_next_target_lun)continue;
		uint8_t target_buffer[EFI_EXT_SCSI_TARGET_BYTES];
		for(size_t j=0;j<sizeof(target_buffer);j++)target_buffer[j]=0xff;
		uint8_t*target=target_buffer;
		uint64_t lun=0;
		status=protocol->get_next_target_lun(protocol,&target,&lun);
		if(status!=EFI_SUCCESS){failure=status;continue;}
		uint8_t cdb[6]={0x12,0,0,0,sizeof(inquiry),0};
		efi_ext_scsi_request_packet packet={
			.in_data_buffer=inquiry,.cdb=cdb,.in_transfer_length=sizeof(inquiry),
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
		found=true;
		break;
	}
	(void)boot->free_pool(handles);
	return check(found)?EFI_SUCCESS:failure;
}

static efi_status nvme_probe(efi_boot_services*boot){
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=boot->locate_handle_buffer(search_by_protocol,&nvme_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS||!count)return EFI_NOT_FOUND;
	bool found=false;
	for(uintn_t i=0;i<count;i++){
		efi_nvm_express_pass_thru*protocol=NULL;
		status=boot->handle_proto(handles[i],&nvme_guid,(void**)&protocol);
		if(status!=EFI_SUCCESS||!protocol||!protocol->pass_thru||!protocol->get_next_namespace)continue;
		uint32_t nsid=UINT32_MAX;
		status=protocol->get_next_namespace(protocol,&nsid);
		if(status!=EFI_SUCCESS||!nsid)continue;
		efi_nvm_express_command command={0};
		efi_nvm_express_completion completion={0};
		command.cdw0=0x06;
		command.flags=EFI_NVM_EXPRESS_CDW10_VALID;
		command.cdw10=1;
		efi_nvm_express_packet packet={
			.transfer_buffer=identify,.transfer_length=sizeof(identify),
			.queue_type=EFI_NVM_EXPRESS_ADMIN_QUEUE,
			.nvme_cmd=&command,.nvme_completion=&completion,
		};
		status=protocol->pass_thru(protocol,0,&packet,NULL);
		if(status!=EFI_SUCCESS||packet.transfer_length!=sizeof(identify)||
			!(identify[0]||identify[1])||(completion.dw3>>16&~1U))continue;
		command=(efi_nvm_express_command){0};
		command.cdw0=0x01;
		command.nsid=nsid;
		packet=(efi_nvm_express_packet){.queue_type=EFI_NVM_EXPRESS_IO_QUEUE,.nvme_cmd=&command};
		if(protocol->pass_thru(protocol,nsid,&packet,NULL)!=EFI_WRITE_PROTECTED)continue;
		found=true;
		break;
	}
	(void)boot->free_pool(handles);
	return check(found)?EFI_SUCCESS:EFI_DEVICE_ERROR;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services)return EFI_LOAD_ERROR;
	efi_status scsi=scsi_probe(system->boot_services);
	if(scsi!=EFI_SUCCESS){
		if(system->con_stdout){
			(void)system->con_stdout->output_string(system->con_stdout,L"EFI SCSI INQUIRY fixture failed status");
			output_status(system,scsi);
			(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
		}
		return EFI_DEVICE_ERROR;
	}
	efi_status nvme=nvme_probe(system->boot_services);
	if(nvme!=EFI_SUCCESS){
		if(system->con_stdout){
			(void)system->con_stdout->output_string(system->con_stdout,L"EFI NVMe Identify fixture failed status");
			output_status(system,nvme);
			(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
		}
		return EFI_DEVICE_ERROR;
	}
	if(system->con_stdout)(void)system->con_stdout->output_string(system->con_stdout,L"EFI storage pass-through probe passed\r\n");
	return EFI_SUCCESS;
}
