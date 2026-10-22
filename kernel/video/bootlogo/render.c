/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The boot logo's pixels. The build rasterises each shape of the logo SVG
 * into a coverage mask (utils/gen-bootlogo.c); here they are box-filtered down
 * to the size on screen once, then drawn turned, moved and faded with
 * bilinear sampling, all in fixed point.
 */

#include"bootlogo-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

extern const uint8_t bootlogo_data[];
extern const uint64_t bootlogo_data_len;

#define BOOTLOGO_HEADER 16U

typedef struct bootlogo_unpack{
	const uint8_t*at;
	const uint8_t*end;
	uint32_t repeat;
	uint32_t literal;
	uint8_t value;
}bootlogo_unpack;

static uint32_t bootlogo_read32(const uint8_t*bytes){
	return (uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
}

/* PackBits: n < 128 copies the next n+1 bytes, n >= 128 repeats the next byte n-126 times. */
static int bootlogo_unpack_row(bootlogo_unpack*unpack,uint8_t*out,size_t count){
	while(count){
		size_t step;
		if(unpack->repeat){
			step=unpack->repeat<count?unpack->repeat:count;
			memset(out,unpack->value,step);
			unpack->repeat-=(uint32_t)step;
		}else if(unpack->literal){
			step=unpack->literal<count?unpack->literal:count;
			if((size_t)(unpack->end-unpack->at)<step)return EINVAL;
			memcpy(out,unpack->at,step);
			unpack->at+=step,unpack->literal-=(uint32_t)step;
		}else{
			uint8_t code;
			if(unpack->at>=unpack->end)return EINVAL;
			code=*unpack->at++;
			if(code<128)unpack->literal=code+1U;
			else{
				if(unpack->at>=unpack->end)return EINVAL;
				unpack->repeat=code-126U;
				unpack->value=*unpack->at++;
			}
			continue;
		}
		out+=step,count-=step;
	}
	return 0;
}

void bootlogo_masks_free(bootlogo_masks*masks){
	if(!masks)return;
	for(size_t i=0;i<masks->count;i++)free(masks->coverage[i]);
	memset(masks,0,sizeof(*masks));
}

/* Each source pixel adds to the destination pixel it falls in; the sums are then averaged. */
static int bootlogo_mask_reduce(
	bootlogo_unpack*unpack,uint32_t source,uint32_t size,uint8_t*row,uint32_t*sums,
	const uint16_t*map,const uint16_t*counts,uint8_t*coverage
){
	int r;
	memset(sums,0,(size_t)size*size*sizeof(*sums));
	for(uint32_t y=0;y<source;y++){
		uint32_t*line=sums+(size_t)map[y]*size;
		if((r=bootlogo_unpack_row(unpack,row,source))!=0)return r;
		for(uint32_t x=0;x<source;x++)line[map[x]]+=row[x];
	}
	for(uint32_t y=0;y<size;y++)for(uint32_t x=0;x<size;x++){
		uint32_t area=(uint32_t)counts[x]*counts[y];
		coverage[(size_t)y*size+x]=(uint8_t)((sums[(size_t)y*size+x]+area/2)/area);
	}
	return 0;
}

int bootlogo_masks_build(bootlogo_masks*masks,uint32_t size){
	const uint8_t*data=bootlogo_data,*packed;
	uint32_t source,count;
	uint16_t*map=NULL,*counts=NULL;
	uint32_t*sums=NULL;
	uint8_t*row=NULL;
	size_t offset;
	int r=0;
	if(!masks||!size)return EINVAL;
	memset(masks,0,sizeof(*masks));
	if(bootlogo_data_len<BOOTLOGO_HEADER||memcmp(data,"AUXLOGO1",8))return EINVAL;
	source=bootlogo_read32(data+8),count=bootlogo_read32(data+12);
	if(source<16||source>4096||!count||count>BOOTLOGO_MAX_LAYERS)return EINVAL;
	if(bootlogo_data_len<BOOTLOGO_HEADER+(uint64_t)count*8U)return EINVAL;
	/* Never sampled up here: a larger logo scales the masks when it is drawn. */
	if(size>source)size=source;
	map=malloc((size_t)source*sizeof(*map));
	counts=calloc(size,sizeof(*counts));
	sums=malloc((size_t)size*size*sizeof(*sums));
	row=malloc(source);
	if(!map||!counts||!sums||!row){
		r=ENOMEM;
		goto done;
	}
	for(uint32_t i=0;i<source;i++){
		map[i]=(uint16_t)((uint64_t)i*size/source);
		counts[map[i]]++;
	}
	masks->size=size;
	offset=BOOTLOGO_HEADER+(size_t)count*8U;
	packed=data+offset;
	for(uint32_t i=0;i<count;i++){
		uint32_t length=bootlogo_read32(data+BOOTLOGO_HEADER+i*8U+4U);
		bootlogo_unpack unpack;
		if(length>bootlogo_data_len-offset){
			r=EINVAL;
			goto done;
		}
		unpack=(bootlogo_unpack){.at=packed,.end=packed+length};
		masks->colors[i]=bootlogo_read32(data+BOOTLOGO_HEADER+i*8U);
		if(!(masks->coverage[i]=malloc((size_t)size*size))){
			r=ENOMEM;
			goto done;
		}
		masks->count=i+1U;
		if((r=bootlogo_mask_reduce(&unpack,source,size,row,sums,map,counts,masks->coverage[i]))!=0)goto done;
		packed+=length,offset+=length;
	}
done:
	free(map),free(counts),free(sums),free(row);
	if(r)bootlogo_masks_free(masks);
	return r;
}

/* sin(pi/2 x) to the x^7 term: x(1.5707963-x^2(0.6459641-x^2(0.0796926-x^2*0.0046818))). */
int32_t bootlogo_sine(uint32_t angle){
	uint32_t quadrant=(angle>>14)&3U;
	int64_t x=angle&0x3FFFU,x2,term;
	int32_t result;
	if(quadrant&1U)x=0x4000-x;
	x2=x*x>>14;
	term=1306-(x2*77>>14);
	term=10584-(x2*term>>14);
	term=25736-(x2*term>>14);
	result=(int32_t)(x*term>>14);
	if(result>0x4000)result=0x4000;
	return quadrant&2U?-result:result;
}

/* Coverage at a point in mask pixels (16.16), sampled between the four nearest pixels. */
static uint32_t bootlogo_sample(const uint8_t*mask,int64_t size,int64_t u,int64_t v){
	int64_t x,y;
	uint32_t fx,fy,p00=0,p10=0,p01=0,p11=0,upper,lower;
	u-=0x8000,v-=0x8000;
	x=u>>16,y=v>>16;
	if(x<-1||y<-1||x>=size||y>=size)return 0;
	fx=(uint32_t)(u>>8)&0xFFU,fy=(uint32_t)(v>>8)&0xFFU;
	if(y>=0){
		if(x>=0)p00=mask[y*size+x];
		if(x+1<size)p10=mask[y*size+x+1];
	}
	if(y+1<size){
		if(x>=0)p01=mask[(y+1)*size+x];
		if(x+1<size)p11=mask[(y+1)*size+x+1];
	}
	upper=p00*(256U-fx)+p10*fx;
	lower=p01*(256U-fx)+p11*fx;
	return (upper*(256U-fy)+lower*fy)>>16;
}

static uint32_t bootlogo_mix(uint32_t under,uint32_t over,uint32_t alpha){
	uint32_t out=0xFF000000U;
	for(unsigned shift=0;shift<24;shift+=8){
		int32_t from=(int32_t)(under>>shift&0xFFU),to=(int32_t)(over>>shift&0xFFU);
		out|=(uint32_t)(from+((to-from)*(int32_t)alpha+127)/255)<<shift;
	}
	return out;
}

void bootlogo_compose(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_masks*masks,const bootlogo_pose*pose,uint32_t background
){
	int64_t size,side,ux,vx,uy,vy;
	int32_t cosine,sine;
	if(!pixels||!masks||!pose)return;
	size=masks->size,side=pose->side;
	if(!masks->count||!pose->alpha||side<(4<<16)){
		for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++)pixels[(size_t)y*stride+x]=background;
		return;
	}
	cosine=bootlogo_sine(pose->angle+BOOTLOGO_TURN/4U),sine=bootlogo_sine(pose->angle);
	/* Mask pixels per destination pixel, turned back by the angle: m = R(-a) d. */
	ux=((int64_t)cosine*size<<18)/side,vx=(-(int64_t)sine*size<<18)/side;
	uy=((int64_t)sine*size<<18)/side,vy=((int64_t)cosine*size<<18)/side;
	for(uint32_t y=0;y<height;y++){
		int64_t dy=((top+y)<<16)+0x8000-pose->y,dx=(left<<16)+0x8000-pose->x;
		int64_t u=(size<<15)+((ux*dx+uy*dy)>>16),v=(size<<15)+((vx*dx+vy*dy)>>16);
		uint32_t*line=pixels+(size_t)y*stride;
		for(uint32_t x=0;x<width;x++,u+=ux,v+=vx){
			uint32_t out=background;
			for(size_t i=0;i<masks->count;i++){
				uint32_t coverage=bootlogo_sample(masks->coverage[i],size,u,v);
				if(coverage)out=bootlogo_mix(out,masks->colors[i],coverage*pose->alpha>>8);
			}
			line[x]=out;
		}
	}
}

int bootlogo_render(uint32_t*pixels,uint32_t side,size_t stride,uint32_t background){
	bootlogo_masks masks;
	bootlogo_pose pose;
	int r;
	if(!pixels||!side||stride<side)return EINVAL;
	if((r=bootlogo_masks_build(&masks,side))!=0)return r;
	pose=(bootlogo_pose){
		.x=(int64_t)side<<15,.y=(int64_t)side<<15,
		.side=(int64_t)side<<16,.angle=0,.alpha=256,
	};
	bootlogo_compose(pixels,stride,0,0,side,side,&masks,&pose,background);
	bootlogo_masks_free(&masks);
	return 0;
}
