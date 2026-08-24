/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<limits.h>

#define BMP_COMPRESSION_RGB 0U
#define BMP_COMPRESSION_BITFIELDS 3U
#define BMP_COMPRESSION_ALPHA_BITFIELDS 6U

static uint16_t bmp_le16(const uint8_t*value){
	return (uint16_t)value[0]|(uint16_t)value[1]<<8;
}

static uint32_t bmp_le32(const uint8_t*value){
	return (uint32_t)value[0]|(uint32_t)value[1]<<8|
		(uint32_t)value[2]<<16|(uint32_t)value[3]<<24;
}

static bool bmp_range(size_t offset,size_t count,size_t length){
	return offset<=length&&count<=length-offset;
}

static uint8_t bmp_mask_component(uint32_t value,uint32_t mask){
	unsigned shift=0;
	uint64_t component,maximum;
	if(!mask)return 255;
	while(!(mask&(1U<<shift)))shift++;
	component=(value&mask)>>shift;
	maximum=mask>>shift;
	return (uint8_t)((component*255U+maximum/2U)/maximum);
}

static bool bmp_mask_contiguous(uint32_t mask){
	if(!mask)return false;
	while(!(mask&1U))mask>>=1;
	return !(mask&(mask+1U));
}

static int bmp_validate_masks(
	uint16_t bits,uint32_t red,uint32_t green,uint32_t blue,uint32_t alpha
){
	uint32_t allowed=bits==32?UINT32_MAX:(1U<<bits)-1U;
	if(!red||!green||!blue||((red|green|blue|alpha)&~allowed)||
		!bmp_mask_contiguous(red)||!bmp_mask_contiguous(green)||
		!bmp_mask_contiguous(blue)||(alpha&&!bmp_mask_contiguous(alpha))||
		(red&green)||(red&blue)||(green&blue)||
		(alpha&&(alpha&red||alpha&green||alpha&blue))){errno=EILSEQ;return -1;}
	return 0;
}

static int bmp_palette_load(
	const uint8_t*data,size_t length,size_t offset,uint32_t entries,
	gui_color*palette
){
	size_t bytes;
	if(entries>256U){errno=EILSEQ;return -1;}
	bytes=(size_t)entries*4U;
	if(!bmp_range(offset,bytes,length)){errno=EILSEQ;return -1;}
	for(uint32_t index=0;index<entries;index++){
		const uint8_t*entry=data+offset+(size_t)index*4U;
		palette[index]=GUI_COLOR(entry[2],entry[1],entry[0],255);
	}
	return 0;
}

static int bmp_decode_row(
	const uint8_t*row,uint32_t width,uint16_t bits,uint32_t compression,
	const gui_color*palette,uint32_t palette_entries,
	uint32_t red_mask,uint32_t green_mask,uint32_t blue_mask,uint32_t alpha_mask,
	gui_color*output
){
	for(uint32_t x=0;x<width;x++){
		uint32_t value,index;
		switch(bits){
		case 1:
			index=(row[x/8U]>>(7U-x%8U))&1U;
			if(index>=palette_entries){errno=EILSEQ;return -1;}
			output[x]=palette[index];
			break;
		case 4:
			value=row[x/2U];
			index=x&1U?value&0xfU:value>>4;
			if(index>=palette_entries){errno=EILSEQ;return -1;}
			output[x]=palette[index];
			break;
		case 8:
			index=row[x];
			if(index>=palette_entries){errno=EILSEQ;return -1;}
			output[x]=palette[index];
			break;
		case 16:
			value=bmp_le16(row+(size_t)x*2U);
			output[x]=GUI_COLOR(
				bmp_mask_component(value,red_mask),
				bmp_mask_component(value,green_mask),
				bmp_mask_component(value,blue_mask),
				alpha_mask?bmp_mask_component(value,alpha_mask):255
			);
			break;
		case 24:
			output[x]=GUI_COLOR(row[(size_t)x*3U+2U],row[(size_t)x*3U+1U],row[(size_t)x*3U],255);
			break;
		case 32:
			if(compression==BMP_COMPRESSION_RGB)
				output[x]=GUI_COLOR(row[(size_t)x*4U+2U],row[(size_t)x*4U+1U],row[(size_t)x*4U],255);
			else{
				value=bmp_le32(row+(size_t)x*4U);
				output[x]=GUI_COLOR(
					bmp_mask_component(value,red_mask),
					bmp_mask_component(value,green_mask),
					bmp_mask_component(value,blue_mask),
					alpha_mask?bmp_mask_component(value,alpha_mask):255
				);
			}
			break;
		default:errno=ENOTSUP;return -1;
		}
	}
	return 0;
}

int image_viewer_decode_bmp(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
){
	gui_color palette[256];
	uint32_t dib_size,pixel_offset,file_size,compression,colors_used;
	uint32_t red_mask=0,green_mask=0,blue_mask=0,alpha_mask=0;
	uint32_t width,height,palette_entries=0;
	int32_t signed_width,signed_height;
	uint16_t planes,bits;
	uint64_t row_bits,row_stride,pixel_bytes,required;
	size_t metadata_end;
	bool top_down;
	if(!data||!image||length<54||data[0]!='B'||data[1]!='M'){
		errno=EILSEQ;
		return -1;
	}
	file_size=bmp_le32(data+2),pixel_offset=bmp_le32(data+10);
	dib_size=bmp_le32(data+14);
	if(dib_size<40){errno=ENOTSUP;return -1;}
	if(dib_size>length-14U){errno=EILSEQ;return -1;}
	signed_width=(int32_t)bmp_le32(data+18);
	signed_height=(int32_t)bmp_le32(data+22);
	planes=bmp_le16(data+26),bits=bmp_le16(data+28);
	compression=bmp_le32(data+30),colors_used=bmp_le32(data+46);
	if(signed_width<=0||!signed_height||signed_height==INT32_MIN||planes!=1){errno=EILSEQ;return -1;}
	width=(uint32_t)signed_width;
	top_down=signed_height<0;
	height=(uint32_t)(top_down?-signed_height:signed_height);
	if(width>GUI_IMAGE_VIEWER_DIMENSION_MAX||height>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		(uint64_t)width*height>GUI_IMAGE_VIEWER_PIXEL_MAX){errno=EFBIG;return -1;}
	if(bits!=1&&bits!=4&&bits!=8&&bits!=16&&bits!=24&&bits!=32){errno=ENOTSUP;return -1;}
	if(compression!=BMP_COMPRESSION_RGB&&compression!=BMP_COMPRESSION_BITFIELDS&&
		compression!=BMP_COMPRESSION_ALPHA_BITFIELDS){errno=ENOTSUP;return -1;}
	if(compression!=BMP_COMPRESSION_RGB&&bits!=16&&bits!=32){errno=ENOTSUP;return -1;}
	metadata_end=14U+dib_size;
	if(compression==BMP_COMPRESSION_BITFIELDS||compression==BMP_COMPRESSION_ALPHA_BITFIELDS){
		if(dib_size>=52){
			red_mask=bmp_le32(data+54),green_mask=bmp_le32(data+58),blue_mask=bmp_le32(data+62);
			if(dib_size>=56)alpha_mask=bmp_le32(data+66);
		}else{
			size_t mask_bytes=compression==BMP_COMPRESSION_ALPHA_BITFIELDS?16U:12U;
			if(!bmp_range(metadata_end,mask_bytes,length)){errno=EILSEQ;return -1;}
			red_mask=bmp_le32(data+metadata_end);
			green_mask=bmp_le32(data+metadata_end+4U);
			blue_mask=bmp_le32(data+metadata_end+8U);
			if(mask_bytes==16U)alpha_mask=bmp_le32(data+metadata_end+12U);
			metadata_end+=mask_bytes;
		}
		if(compression==BMP_COMPRESSION_ALPHA_BITFIELDS&&!alpha_mask){errno=EILSEQ;return -1;}
		if(bmp_validate_masks(bits,red_mask,green_mask,blue_mask,alpha_mask)<0)return -1;
	}else if(bits==16){
		red_mask=0x7c00U,green_mask=0x03e0U,blue_mask=0x001fU;
	}
	if(bits<=8){
		palette_entries=colors_used?:1U<<bits;
		if(!palette_entries||palette_entries>(1U<<bits)||
			bmp_palette_load(data,length,metadata_end,palette_entries,palette)<0)return -1;
		metadata_end+=(size_t)palette_entries*4U;
	}
	if(pixel_offset<metadata_end||pixel_offset>length){errno=EILSEQ;return -1;}
	row_bits=(uint64_t)width*bits;
	row_stride=((row_bits+31U)/32U)*4U;
	pixel_bytes=row_stride*height;
	required=(uint64_t)pixel_offset+pixel_bytes;
	if(required>length||(file_size&&((uint64_t)file_size<required||file_size>length))){
		errno=EILSEQ;
		return -1;
	}
	if(gui_image_viewer_image_allocate(
		image,width,height,GUI_IMAGE_VIEWER_FORMAT_BMP
	)<0)return -1;
	for(uint32_t y=0;y<height;y++){
		uint32_t source_y=top_down?y:height-1U-y;
		const uint8_t*row=data+pixel_offset+(size_t)(row_stride*source_y);
		if(bmp_decode_row(
			row,width,bits,compression,palette,palette_entries,
			red_mask,green_mask,blue_mask,alpha_mask,
			image->pixels+(size_t)y*width
		)<0){gui_image_viewer_image_destroy(image);return -1;}
	}
	return 0;
}
