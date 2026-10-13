/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/graphics_output.h>
#include<efi/protocols/edid.h>
#include<limits.h>

static efi_system_table*system;
static efi_graphics_output_protocol*gop;
static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static const efi_guid discovered_guid=EFI_EDID_DISCOVERED_PROTOCOL_GUID;
static const efi_guid active_guid=EFI_EDID_ACTIVE_PROTOCOL_GUID;

void*memcpy(void*dest,const void*src,size_t size){
	volatile uint8_t*d=dest;
	const uint8_t*s=src;
	for(size_t i=0;i<size;i++)d[i]=s[i];
	return dest;
}

void*memset(void*dest,int value,size_t size){
	volatile uint8_t*d=dest;
	for(size_t i=0;i<size;i++)d[i]=(uint8_t)value;
	return dest;
}

static bool check(bool condition,const char16*description){
	if(condition)return true;
	system->con_stdout->output_string(system->con_stdout,L"EFI GOP probe failed: ");
	system->con_stdout->output_string(system->con_stdout,(char16*)description);
	system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return false;
}

static bool pixel_equal(const efi_graphics_output_blt_pixel*a,const efi_graphics_output_blt_pixel*b){
	return a->red==b->red&&a->green==b->green&&a->blue==b->blue;
}

static bool blt_test(void){
	efi_graphics_output_blt_pixel fill={.blue=51,.green=77,.red=193},readback[20],pattern[20];
	for(unsigned i=0;i<ARRAY_SIZE(pattern);i++)pattern[i]=(efi_graphics_output_blt_pixel){.blue=i+11,.green=i+31,.red=i+81};
	if(!check(gop->blt(gop,&fill,efi_blt_video_fill,0,0,2,3,3,2,0)==EFI_SUCCESS,L"Blt fill uses stack Height"))return false;
	memset(readback,0xa5,sizeof(readback));
	if(!check(gop->blt(gop,readback,efi_blt_video_to_blt_buffer,2,3,1,1,3,2,5*sizeof(*readback))==EFI_SUCCESS,
		L"Blt read uses stack Height and Delta"))return false;
	for(unsigned y=1;y<3;y++)for(unsigned x=1;x<4;x++)if(!check(pixel_equal(&readback[y*5+x],&fill),L"filled pixels survive padded readback"))return false;
	if(!check(readback[0].red==0xa5&&readback[9].red==0xa5,L"Blt preserves row padding and output guards"))return false;
	if(!check(gop->blt(gop,pattern,efi_blt_buffer_to_video,1,1,8,9,3,2,5*sizeof(*pattern))==EFI_SUCCESS,L"padded source rectangle"))return false;
	if(!check(gop->blt(gop,NULL,efi_blt_video_to_video,8,9,9,10,3,2,0)==EFI_SUCCESS,L"overlapping video copy"))return false;
	memset(readback,0,sizeof(readback));
	if(!check(gop->blt(gop,readback,efi_blt_video_to_blt_buffer,9,10,0,0,3,2,0)==EFI_SUCCESS,L"read overlap result"))return false;
	for(unsigned y=0;y<2;y++)for(unsigned x=0;x<3;x++)
		if(!check(pixel_equal(&readback[y*3+x],&pattern[(y+1)*5+x+1]),L"overlap preserves source pixels"))return false;
	if(!check(gop->blt(gop,&fill,efi_blt_video_fill,0,0,gop->mode->info->width,0,1,1,0)==EFI_INVALID_PARAMETER,L"out-of-bounds video rectangle"))return false;
	if(!check(gop->blt(gop,pattern,efi_blt_buffer_to_video,1,0,0,0,3,2,0)==EFI_INVALID_PARAMETER,L"subrectangle needs Delta"))return false;
	if(!check(gop->blt(gop,pattern,efi_blt_buffer_to_video,0,0,0,0,3,2,4)==EFI_INVALID_PARAMETER,L"short row stride"))return false;
	if(!check(gop->blt(gop,(void*)1,efi_blt_buffer_to_video,0,0,0,0,3,2,0)==EFI_INVALID_PARAMETER,L"unmapped source"))return false;
	return check(gop->blt(NULL,&fill,efi_blt_video_fill,0,0,0,0,1,1,0)==EFI_INVALID_PARAMETER,L"invalid This");
}

static bool direct_test(void){
	efi_graphics_output_protocol_mode*mode=gop->mode;
	if(mode->info->format==PIXEL_BLT_ONLY){
		if(!check(!mode->fb_base.uintn&&!mode->fb_size,L"BLT-only mode exposes no raw framebuffer"))return false;
		efi_graphics_output_blt_pixel pixel={.blue=83,.green=201,.red=17};
		if(!check(gop->blt(gop,&pixel,efi_blt_video_fill,0,0,0,0,32,32,0)==EFI_SUCCESS,L"BLT-only scanout presents pixels"))return false;
	}else{
		if(!check(mode->fb_base.uintn&&mode->fb_size==(uintn_t)mode->info->scan*mode->info->height*4,L"physical linear framebuffer extent"))return false;
		if(!check(system->boot_services->free_pool(mode->fb_base.ptr)==EFI_INVALID_PARAMETER,L"FreePool rejects object-owned framebuffer"))return false;
		if(!check(system->boot_services->free_pages(mode->fb_base,1)==EFI_NOT_FOUND,L"FreePages rejects object-owned framebuffer"))return false;
		volatile efi_graphics_output_blt_pixel*fb=mode->fb_base.ptr;
		for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++)fb[y*mode->info->scan+x]=(efi_graphics_output_blt_pixel){.blue=83,.green=201,.red=17};
	}
	if(!check(system->con_stdin->reset(system->con_stdin,false)==EFI_SUCCESS,L"reset screenshot acknowledgement input"))return false;
	system->con_stdout->output_string(system->con_stdout,L"EFI GOP scanout ready\r\n");
	/* No GOP calls after direct stores: host observes autonomous display refresh. */
	efi_input_key key;
	for(unsigned i=0;i<5000;i++){
		if(system->con_stdin->read_key_stroke(system->con_stdin,&key)==EFI_SUCCESS)return check(key.unicode_char==L'\r',L"host screenshot acknowledgement");
		system->boot_services->stall(1000);
	}
	return check(false,L"host did not observe framebuffer pixels");
}

static bool edid_test(void){
	uintn_t count=0;
	efi_handle*handles=NULL;
	if(!check(system->boot_services->locate_handle_buffer(search_by_protocol,&gop_guid,NULL,&count,&handles)==EFI_SUCCESS,
		L"locate actual GOP child handles"))return false;
	bool found=false,valid=false;
	for(uintn_t i=0;i<count;i++){
		efi_graphics_output_protocol*protocol=NULL;
		if(system->boot_services->handle_proto(handles[i],&gop_guid,(void**)&protocol)!=EFI_SUCCESS||protocol!=gop)continue;
		found=true;
		efi_edid_discovered_protocol*discovered=NULL;
		efi_edid_active_protocol*active=NULL;
		valid=system->boot_services->handle_proto(handles[i],&discovered_guid,(void**)&discovered)==EFI_SUCCESS&&
			system->boot_services->handle_proto(handles[i],&active_guid,(void**)&active)==EFI_SUCCESS;
		if(!check(valid&&discovered&&active,L"EDID protocols share the actual GOP handle")){
			valid=false;
			break;
		}
		if(!discovered->size){
			valid=check(!discovered->edid&&!active->size&&!active->edid,L"unavailable EDID has zero length and NULL buffers");
			break;
		}
		if(!check(discovered->size>=128&&!(discovered->size%128)&&discovered->edid&&
			active->size==discovered->size&&active->edid,L"available backend EDID contains complete blocks")){
			valid=false;
			break;
		}
		valid=discovered->edid[0]==0&&discovered->edid[1]==255&&discovered->edid[7]==0&&
			discovered->size==(uint32_t)(discovered->edid[126]+1)*128;
		for(uintn_t at=0;valid&&at<discovered->size;at+=128){
			uint8_t sum=0;
			for(uintn_t j=0;j<128;j++){
				sum+=discovered->edid[at+j];
				if(discovered->edid[at+j]!=active->edid[at+j])valid=false;
			}
			if(sum)valid=false;
		}
		break;
	}
	if(system->boot_services->free_pool(handles)!=EFI_SUCCESS)return false;
	return check(found&&valid,L"genuine multi-block EDID and active payload checksums");
}

efi_status efi_entry(efi_handle image,efi_system_table*table){
	(void)image;
	system=table;
	if(!system||!system->boot_services||!system->con_stdout||!system->con_stdin)return EFI_LOAD_ERROR;
	if(!check(system->boot_services->locate_proto(&gop_guid,NULL,(void**)&gop)==EFI_SUCCESS,L"real GOP discovery"))return EFI_COMPROMISED_DATA;
	if(!check(gop&&gop->mode&&gop->query_mode&&gop->set_mode&&gop->blt,L"complete methods"))return EFI_COMPROMISED_DATA;
	if(!check(gop->mode->mode<gop->mode->max_mode&&gop->mode->info&&gop->mode->info->width>=64&&gop->mode->info->height>=64,
		L"published initial mode before SetMode"))return EFI_COMPROMISED_DATA;
	if(!edid_test()||!direct_test())return EFI_COMPROMISED_DATA;
	efi_graphics_output_mode_information*info=NULL;
	uintn_t size=0;
	if(!check(gop->query_mode(gop,0,&size,&info)==EFI_SUCCESS&&size==sizeof(*info)&&info&&info->width>=64&&info->height>=64,L"QueryMode owned result"))
		return EFI_COMPROMISED_DATA;
	if(!check((info->format==PIXEL_BGRA8888||info->format==PIXEL_BLT_ONLY)&&info->scan==info->width,L"actual exported GOP pixel format"))
		return EFI_COMPROMISED_DATA;
	if(!check(system->boot_services->free_pool(info)==EFI_SUCCESS,L"QueryMode result belongs to AllocatePool"))return EFI_COMPROMISED_DATA;
	if(!check(gop->set_mode(gop,0)==EFI_SUCCESS,L"select real scanout mode"))return EFI_COMPROMISED_DATA;
	efi_graphics_output_protocol_mode*mode=gop->mode;
	mode->max_mode=0;
	mode->fb_base.uintn=1;
	mode->fb_size=UINTN_MAX;
	gop->mode=(void*)1;
	efi_status status=gop->query_mode(gop,0,&size,&info);
	bool preserved=gop->mode==(void*)1;
	gop->mode=mode;
	bool framebuffer=mode->info->format==PIXEL_BLT_ONLY?!mode->fb_base.uintn&&!mode->fb_size:mode->fb_base.uintn>1&&mode->fb_size!=UINTN_MAX;
	if(!check(status==EFI_SUCCESS&&preserved&&framebuffer,L"writable public Mode does not replace private state"))
		return EFI_COMPROMISED_DATA;
	if(system->boot_services->free_pool(info)!=EFI_SUCCESS)return EFI_COMPROMISED_DATA;
	if(!blt_test())return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI GOP framebuffer service probe passed\r\n");
}
