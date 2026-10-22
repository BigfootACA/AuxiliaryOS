/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * gen-bootlogo SVG OUTPUT [HEIGHT]
 *
 * Rasterises each shape of an SVG on its own into a coverage mask HEIGHT
 * pixels tall, as wide as the viewBox's proportions make it, and writes them
 * with their colours, so the kernel can draw the SVG at any size and angle
 * without a parser of its own.
 *
 * Layout, little endian: "AUXLOGO2", u32 width, u32 height, u32 layer count,
 * then per layer u32 colour (0xAARRGGBB) and u32 packed length, then each
 * layer's PackBits data: a byte n < 128 copies the next n+1 bytes, a byte
 * n >= 128 repeats the next byte n-126 times.
 */

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<errno.h>
#include"nanosvg.h"
#include"nanosvgrast.h"

#define BOOTLOGO_DEFAULT_SIZE 512U
#define BOOTLOGO_MAX_LAYERS 8U

typedef struct packed{
	uint8_t*data;
	size_t length;
	size_t capacity;
}packed;

static int packed_put(packed*out,uint8_t byte){
	if(out->length==out->capacity){
		size_t capacity=out->capacity?out->capacity*2:4096;
		uint8_t*data=realloc(out->data,capacity);
		if(!data)return -1;
		out->data=data,out->capacity=capacity;
	}
	out->data[out->length++]=byte;
	return 0;
}

static int pack(const uint8_t*source,size_t count,packed*out){
	size_t at=0;
	while(at<count){
		size_t run=1;
		while(at+run<count&&run<129&&source[at+run]==source[at])run++;
		if(run>=2){
			if(packed_put(out,(uint8_t)(run+126))||packed_put(out,source[at]))return -1;
			at+=run;
			continue;
		}
		size_t literal=1;
		while(at+literal<count&&literal<128){
			if(at+literal+1<count&&source[at+literal]==source[at+literal+1])break;
			literal++;
		}
		if(packed_put(out,(uint8_t)(literal-1)))return -1;
		for(size_t i=0;i<literal;i++)if(packed_put(out,source[at+i]))return -1;
		at+=literal;
	}
	return 0;
}

static int put32(FILE*file,uint32_t value){
	uint8_t bytes[4]={(uint8_t)value,(uint8_t)(value>>8),(uint8_t)(value>>16),(uint8_t)(value>>24)};
	return fwrite(bytes,1,4,file)==4?0:-1;
}

/* NanoSVG keeps colours as 0xAABBGGRR; the shape's opacity scales the alpha. */
static uint32_t shape_color(const NSVGshape*shape){
	const NSVGpaint*paint=shape->fill.type==NSVG_PAINT_COLOR?&shape->fill:&shape->stroke;
	uint32_t abgr=paint->color;
	uint32_t alpha=(uint32_t)((float)(abgr>>24)*shape->opacity+0.5f);
	if(alpha>255)alpha=255;
	return alpha<<24|(abgr&0xFFU)<<16|(abgr&0xFF00U)|(abgr>>16&0xFFU);
}

int main(int argc,char**argv){
	NSVGimage*image;
	NSVGrasterizer*rasterizer;
	NSVGshape*shape;
	packed layers[BOOTLOGO_MAX_LAYERS]={0};
	uint32_t colors[BOOTLOGO_MAX_LAYERS];
	uint32_t width,height=BOOTLOGO_DEFAULT_SIZE,count=0;
	uint8_t*pixels,*coverage;
	size_t area;
	FILE*file;
	if(argc!=3&&argc!=4){
		fprintf(stderr,"Usage: %s SVG OUTPUT [HEIGHT]\n",argv[0]);
		return 2;
	}
	if(argc==4)height=(uint32_t)strtoul(argv[3],NULL,10);
	if(height<16||height>4096){
		fprintf(stderr,"gen-bootlogo: bad height %u\n",height);
		return 2;
	}
	if(!(image=nsvgParseFromFile(argv[1],"px",96.0f))){
		fprintf(stderr,"gen-bootlogo: cannot parse %s\n",argv[1]);
		return 1;
	}
	if(image->width<=0||image->height<=0){
		fprintf(stderr,"gen-bootlogo: %s has an empty viewBox\n",argv[1]);
		return 1;
	}
	width=(uint32_t)((float)height*image->width/image->height+0.5f);
	if(width<1||width>16384){
		fprintf(stderr,"gen-bootlogo: %s is too wide for its height\n",argv[1]);
		return 1;
	}
	area=(size_t)width*height;
	rasterizer=nsvgCreateRasterizer();
	pixels=malloc(area*4);
	coverage=malloc(area);
	if(!rasterizer||!pixels||!coverage){
		fprintf(stderr,"gen-bootlogo: out of memory\n");
		return 1;
	}
	/* One shape visible at a time: each becomes a layer of its own colour. */
	for(shape=image->shapes;shape;shape=shape->next){
		NSVGshape*other;
		if(!(shape->flags&NSVG_FLAGS_VISIBLE))continue;
		if(count==BOOTLOGO_MAX_LAYERS){
			fprintf(stderr,"gen-bootlogo: more than %u shapes\n",BOOTLOGO_MAX_LAYERS);
			return 1;
		}
		for(other=image->shapes;other;other=other->next)
			if(other!=shape)other->flags&=(char)~NSVG_FLAGS_VISIBLE;
		memset(pixels,0,area*4);
		nsvgRasterize(rasterizer,image,0,0,(float)height/image->height,pixels,(int)width,(int)height,(int)width*4);
		for(other=image->shapes;other;other=other->next)other->flags|=NSVG_FLAGS_VISIBLE;
		for(size_t i=0;i<area;i++)coverage[i]=pixels[i*4+3];
		colors[count]=shape_color(shape)|0xFF000000U;
		if(pack(coverage,area,&layers[count])){
			fprintf(stderr,"gen-bootlogo: out of memory\n");
			return 1;
		}
		count++;
	}
	if(!count){
		fprintf(stderr,"gen-bootlogo: %s has no visible shapes\n",argv[1]);
		return 1;
	}
	if(!(file=fopen(argv[2],"wb"))){
		fprintf(stderr,"gen-bootlogo: %s: %s\n",argv[2],strerror(errno));
		return 1;
	}
	int bad=fwrite("AUXLOGO2",1,8,file)!=8||put32(file,width)||put32(file,height)||put32(file,count);
	for(uint32_t i=0;i<count&&!bad;i++)bad=put32(file,colors[i])||put32(file,(uint32_t)layers[i].length);
	for(uint32_t i=0;i<count&&!bad;i++)bad=fwrite(layers[i].data,1,layers[i].length,file)!=layers[i].length;
	if(fclose(file)||bad){
		fprintf(stderr,"gen-bootlogo: write %s failed\n",argv[2]);
		remove(argv[2]);
		return 1;
	}
	for(uint32_t i=0;i<count;i++)free(layers[i].data);
	free(pixels),free(coverage);
	nsvgDeleteRasterizer(rasterizer);
	nsvgDelete(image);
	return 0;
}
