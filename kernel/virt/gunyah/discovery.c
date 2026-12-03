/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gunyah-private.h"
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>

#define GH_INFO_VALID BIT(31)
#define GH_INFO_OWNER_RM 3U
#define GH_INFO_ID_RM 0U
#define GH_BOOT_MAGIC UINT32_C(0xc06b0071)

static bool range_ok(size_t offset,size_t length,size_t size){
	return offset<=size&&length<=size-offset;
}

bool gh_rm_virq_valid(uint32_t virq){
	return (virq>=32&&virq<=1019)||(virq>=4096&&virq<=5119);
}

int gh_rm_parse_info_area(const void*data,size_t size,gh_rm_endpoint*out){
	const uint8_t*bytes=data;
	uint64_t caps[2]={0};
	uint32_t virqs[2]={0},depth[2]={0},max_size[2]={0};
	unsigned found=0;
	size_t directory_end = SIZE_MAX;
	if(!data||!out||size<16||size>1024*1024)return EINVAL;
	for(size_t cursor=0;cursor+16<=size;cursor+=16){
		uint32_t offset=gh_get_le32(bytes+cursor+8);
		if (!offset) {
			directory_end = MIN(directory_end, cursor + 16);
			break;
		}
		if (offset < cursor + 16 || offset > size || offset&15)
			return EPROTO;
		directory_end = MIN(directory_end, (size_t)offset);
		if (cursor + 16 >= directory_end)
			break;
	}
	if (directory_end == SIZE_MAX || !directory_end)
		return ENODEV;
	for(size_t cursor=0;cursor+16<=directory_end;cursor+=16){
		uint16_t id=gh_get_le16(bytes+cursor);
		uint16_t owner=gh_get_le16(bytes+cursor+2);
		uint32_t length=gh_get_le32(bytes+cursor+4);
		uint32_t offset=gh_get_le32(bytes+cursor+8);
		uint32_t flags=gh_get_le32(bytes+cursor+12);
		if(!(flags&GH_INFO_VALID)||owner!=GH_INFO_OWNER_RM||id!=GH_INFO_ID_RM)continue;
		if(found||length!=40||!range_ok(offset,length,size)||offset<directory_end)return EPROTO;
		const uint8_t*p=bytes+offset;
		if(gh_get_le64(p)==UINT64_MAX||gh_get_le64(p+8)==UINT64_MAX||
			!gh_get_le64(p)||!gh_get_le64(p+8))return EPROTO;
		caps[0]=gh_get_le64(p);caps[1]=gh_get_le64(p+8);
		virqs[0]=gh_get_le32(p+16);virqs[1]=gh_get_le32(p+20);
		depth[0]=gh_get_le32(p+24);depth[1]=gh_get_le32(p+32);
		max_size[0]=gh_get_le32(p+28);max_size[1]=gh_get_le32(p+36);
		if(caps[0]==caps[1]||virqs[0]==virqs[1]||!gh_rm_virq_valid(virqs[0])||
			!gh_rm_virq_valid(virqs[1])||!depth[0]||!depth[1]||
			max_size[0]<GH_RM_PACKET_SIZE||max_size[1]<GH_RM_PACKET_SIZE)return EPROTO;
		found=1;
	}
	if(!found)return ENODEV;
	*out=(gh_rm_endpoint){.source_tag=GH_RM_IO_SOURCE_INFO_AREA,
		.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ,.tx_cap=caps[0],.rx_cap=caps[1],
		.tx_virq=virqs[0],.rx_virq=virqs[1],
		.tx_irq_type=IRQ_TYPE_EDGE_RISING,.rx_irq_type=IRQ_TYPE_EDGE_RISING,
		.tx_depth=depth[0],.rx_depth=depth[1],
		.tx_max_size=max_size[0],.rx_max_size=max_size[1]};
	return 0;
}

int gh_rm_discover_fdt(fdt tree,gh_rm_endpoint*out){
	if(!tree||!out||fdt_check_header(tree))return EINVAL;
	gh_rm_endpoint mainline={0},downstream={0};
	unsigned mainline_matches=0,downstream_matches=0;
	for(int node=-1;(node=fdt_next_node(tree,node,NULL))>=0;){
		of_node candidate={.fdt=&tree,.node=node};
		uint64_t tx,rx;
		if(!gh_rm_dt_caps(&candidate,&tx,&rx)){
			gh_rm_endpoint endpoint={.source_tag=GH_RM_IO_SOURCE_MAINLINE_DT,
				.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ,.tx_cap=tx,.rx_cap=rx};
			int parent=fdt_parent_offset(tree,node);
			if(parent>=0&&(!fdt_node_check_compatible(tree,parent,"qcom,gunyah-hypervisor")||
				!fdt_node_check_compatible(tree,parent,"qcom,haven-hypervisor")))
				endpoint.source_tag=GH_RM_IO_SOURCE_DOWNSTREAM_DT;
			unsigned irqs[2];
			irq_type types[2];
			unsigned count=0;
			int irq_result=of_irq_get_array(&candidate,irqs,types,2,&count);
			if(irq_result)return irq_result==ENOENT?EPROTO:irq_result;
			if(count!=2||irqs[0]==irqs[1]||!irqs[0]||!irqs[1])return EPROTO;
			endpoint.tx_virq=irqs[0];endpoint.rx_virq=irqs[1];
			endpoint.tx_irq_type=types[0];endpoint.rx_irq_type=types[1];
			char*transport=of_read_string(&candidate,"gunyah,rm-transport",NULL);
			if(transport){
				if(!strcmp(transport,"mailbox"))endpoint.transport=GH_RM_IO_TRANSPORT_MAILBOX_MSGQ;
				else if(strcmp(transport,"direct-msgq")){free(transport);return EINVAL;}
				free(transport);
			}
			gh_rm_endpoint*found=endpoint.source_tag==GH_RM_IO_SOURCE_MAINLINE_DT?
				&mainline:&downstream;
			unsigned*matches=endpoint.source_tag==GH_RM_IO_SOURCE_MAINLINE_DT?
				&mainline_matches:&downstream_matches;
			if(!*matches)*found=endpoint;
			else if(!gh_rm_endpoint_equal(found,&endpoint))return EPROTO;
			(*matches)++;
		}
	}
	if(mainline_matches)*out=mainline;
	else if(downstream_matches)*out=downstream;
	else return ENODEV;
	return 0;
}

int gh_rm_parse_boot_info(const void*data,size_t size,gh_rm_boot_info*out){
	const uint8_t*p=data;
	if(!data||!out||size<88)return EINVAL;
	uint32_t magic=gh_get_le32(p),version=gh_get_le32(p+4),length=gh_get_le32(p+8),count=gh_get_le32(p+20);
	if(magic!=GH_BOOT_MAGIC||version!=1||length<88||length>size||count>4)return EPROTO;
	gh_rm_boot_info result={.version=version,.size=length,.dtbo_count=count};
	for(unsigned i=0;i<count;i++){
		uint64_t base=gh_get_le64(p+24+i*16),span=gh_get_le64(p+32+i*16);
		if(!base||!span||span>64*1024||base>UINT64_MAX-span)return EPROTO;
		for(unsigned j=0;j<i;j++)if(result.dtbo[j].base==base||
			!(base+span<=result.dtbo[j].base||result.dtbo[j].base+result.dtbo[j].size<=base))return EPROTO;
		result.dtbo[i]=(typeof(result.dtbo[i])){.base=base,.size=span};
	}
	*out=result;
	return 0;
}

bool gh_rm_endpoint_equal(const gh_rm_endpoint*a,const gh_rm_endpoint*b){
	return a&&b&&!memcmp(a,b,sizeof(*a));
}
