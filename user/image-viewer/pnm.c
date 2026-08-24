/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<limits.h>

typedef struct pnm_reader pnm_reader;

struct pnm_reader{
	const uint8_t*data;
	size_t length;
	size_t offset;
};

static bool pnm_space(uint8_t value){
	return value==' '||value=='\t'||value=='\r'||value=='\n'||value=='\v'||value=='\f';
}

static int pnm_skip(pnm_reader*reader){
	for(;;){
		while(reader->offset<reader->length&&pnm_space(reader->data[reader->offset]))
			reader->offset++;
		if(reader->offset>=reader->length||reader->data[reader->offset]!='#')return 0;
		while(reader->offset<reader->length&&reader->data[reader->offset]!='\n')
			reader->offset++;
	}
}

static int pnm_uint(pnm_reader*reader,uint32_t*value){
	uint64_t parsed=0;
	size_t start;
	if(pnm_skip(reader)<0)return -1;
	start=reader->offset;
	while(reader->offset<reader->length&&reader->data[reader->offset]>='0'&&
		reader->data[reader->offset]<='9'){
		parsed=parsed*10U+(reader->data[reader->offset++]-'0');
		if(parsed>UINT32_MAX){errno=EOVERFLOW;return -1;}
	}
	if(reader->offset==start){errno=EILSEQ;return -1;}
	if(reader->offset<reader->length&&!pnm_space(reader->data[reader->offset])&&
		reader->data[reader->offset]!='#'){errno=EILSEQ;return -1;}
	*value=(uint32_t)parsed;
	return 0;
}

static int pnm_binary_start(pnm_reader*reader){
	uint8_t separator;
	if(reader->offset>=reader->length){errno=EILSEQ;return -1;}
	if(reader->data[reader->offset]=='#'){
		while(reader->offset<reader->length&&reader->data[reader->offset]!='\n')
			reader->offset++;
		if(reader->offset>=reader->length){errno=EILSEQ;return -1;}
		reader->offset++;
		return 0;
	}
	separator=reader->data[reader->offset++];
	if(!pnm_space(separator)){errno=EILSEQ;return -1;}
	if(separator=='\r'&&reader->offset<reader->length&&reader->data[reader->offset]=='\n')
		reader->offset++;
	return 0;
}

static uint8_t pnm_scale(uint32_t value,uint32_t maximum){
	return (uint8_t)(((uint64_t)value*255U+maximum/2U)/maximum);
}

static int pnm_header(
	pnm_reader*reader,unsigned type,uint32_t*width,uint32_t*height,
	uint32_t*maximum,gui_image_viewer_format*format
){
	if(pnm_uint(reader,width)<0||pnm_uint(reader,height)<0)return -1;
	if(!*width||!*height){errno=EILSEQ;return -1;}
	if(*width>GUI_IMAGE_VIEWER_DIMENSION_MAX||*height>GUI_IMAGE_VIEWER_DIMENSION_MAX||
		(uint64_t)(*width)*(*height)>GUI_IMAGE_VIEWER_PIXEL_MAX){errno=EFBIG;return -1;}
	if(type==1||type==4)*maximum=1;
	else if(pnm_uint(reader,maximum)<0)return -1;
	if(!*maximum||*maximum>65535U){errno=ENOTSUP;return -1;}
	*format=type==1||type==4?GUI_IMAGE_VIEWER_FORMAT_PBM:
		type==2||type==5?GUI_IMAGE_VIEWER_FORMAT_PGM:GUI_IMAGE_VIEWER_FORMAT_PPM;
	return 0;
}

static int pnm_decode_ascii(
	pnm_reader*reader,unsigned type,uint32_t width,uint32_t height,
	uint32_t maximum,gui_image_viewer_image*image
){
	for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++){
		uint32_t red,green,blue;
		if(pnm_uint(reader,&red)<0)return -1;
		if(red>maximum){errno=EILSEQ;return -1;}
		if(type==1){
			red=red?0:255;
			image->pixels[(size_t)y*width+x]=GUI_COLOR(red,red,red,255);
			continue;
		}
		if(type==2){
			red=pnm_scale(red,maximum);
			image->pixels[(size_t)y*width+x]=GUI_COLOR(red,red,red,255);
			continue;
		}
		if(pnm_uint(reader,&green)<0||pnm_uint(reader,&blue)<0)return -1;
		if(green>maximum||blue>maximum){errno=EILSEQ;return -1;}
		image->pixels[(size_t)y*width+x]=GUI_COLOR(
			pnm_scale(red,maximum),pnm_scale(green,maximum),
			pnm_scale(blue,maximum),255
		);
	}
	return 0;
}

static uint32_t pnm_binary_sample(const uint8_t*data,unsigned bytes){
	if(bytes==1)return data[0];
	return (uint32_t)data[0]<<8|data[1];
}

static int pnm_decode_binary(
	pnm_reader*reader,unsigned type,uint32_t width,uint32_t height,
	uint32_t maximum,gui_image_viewer_image*image
){
	uint64_t samples,bytes_needed;
	unsigned channels=type==6?3U:1U;
	unsigned sample_bytes=maximum>255U?2U:1U;
	if(pnm_binary_start(reader)<0)return -1;
	if(type==4){
		uint64_t row_bytes=((uint64_t)width+7U)/8U;
		bytes_needed=row_bytes*height;
		if(bytes_needed>reader->length-reader->offset){errno=EILSEQ;return -1;}
		for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++){
			uint8_t packed=reader->data[reader->offset+(size_t)(row_bytes*y)+x/8U];
			uint8_t value=packed&(uint8_t)(1U<<(7U-x%8U))?0:255;
			image->pixels[(size_t)y*width+x]=GUI_COLOR(value,value,value,255);
		}
		return 0;
	}
	samples=(uint64_t)width*height*channels;
	bytes_needed=samples*sample_bytes;
	if(bytes_needed>reader->length-reader->offset){errno=EILSEQ;return -1;}
	for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++){
		uint32_t values[3]={0,0,0};
		for(unsigned channel=0;channel<channels;channel++){
			values[channel]=pnm_binary_sample(reader->data+reader->offset,sample_bytes);
			reader->offset+=sample_bytes;
			if(values[channel]>maximum){errno=EILSEQ;return -1;}
		}
		if(channels==1)values[1]=values[2]=values[0];
		image->pixels[(size_t)y*width+x]=GUI_COLOR(
			pnm_scale(values[0],maximum),pnm_scale(values[1],maximum),
			pnm_scale(values[2],maximum),255
		);
	}
	return 0;
}

int image_viewer_decode_pnm(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
){
	pnm_reader reader={data,length,2};
	gui_image_viewer_format format;
	uint32_t width,height,maximum;
	unsigned type;
	int result;
	if(!data||!image||length<2||data[0]!='P'||data[1]<'1'||data[1]>'6'){
		errno=EILSEQ;
		return -1;
	}
	type=data[1]-'0';
	if(pnm_header(&reader,type,&width,&height,&maximum,&format)<0)return -1;
	if(gui_image_viewer_image_allocate(image,width,height,format)<0)return -1;
	if(type<=3)result=pnm_decode_ascii(&reader,type,width,height,maximum,image);
	else result=pnm_decode_binary(&reader,type,width,height,maximum,image);
	if(result<0)gui_image_viewer_image_destroy(image);
	return result;
}
