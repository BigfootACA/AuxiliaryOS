/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The boot logo's pixels. The build rasterises each shape of the logo and
 * wordmark SVGs into a coverage mask (utils/gen-bootlogo.c); here they are
 * box-filtered down to the size on screen once, then drawn turned, moved and
 * faded with bilinear sampling, all in fixed point.
 */

#include"bootlogo-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/video/color.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/task/task.h>

#define BOOTLOGO_HEADER 20U

typedef struct bootlogo_unpack{
	const uint8_t*at;
	const uint8_t*end;
	uint32_t repeat;
	uint32_t literal;
	uint8_t value;
}bootlogo_unpack;

/* Per destination axis: which pixel each source pixel falls in, and how many fall in each. */
typedef struct bootlogo_axis{
	uint16_t*map;
	uint16_t*counts;
}bootlogo_axis;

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

static void bootlogo_axis_free(bootlogo_axis*axis){
	free(axis->map),free(axis->counts);
	axis->map=NULL,axis->counts=NULL;
}

static int bootlogo_axis_make(bootlogo_axis*axis,uint32_t source,uint32_t size){
	axis->map=malloc((size_t)source*sizeof(*axis->map));
	axis->counts=calloc(size,sizeof(*axis->counts));
	if(!axis->map||!axis->counts){
		bootlogo_axis_free(axis);
		return ENOMEM;
	}
	for(uint32_t i=0;i<source;i++){
		axis->map[i]=(uint16_t)((uint64_t)i*size/source);
		axis->counts[axis->map[i]]++;
	}
	return 0;
}

/* Each source pixel adds to the destination pixel it falls in; the sums are then averaged. */
static int bootlogo_mask_reduce(
	bootlogo_unpack*unpack,const bootlogo_masks*masks,uint32_t source_width,uint32_t source_height,
	const bootlogo_axis*across,const bootlogo_axis*down,uint8_t*row,uint32_t*sums,uint8_t*coverage
){
	uint32_t width=masks->width,height=masks->height;
	int r;
	memset(sums,0,(size_t)width*height*sizeof(*sums));
	for(uint32_t y=0;y<source_height;y++){
		uint32_t*line=sums+(size_t)down->map[y]*width;
		if((r=bootlogo_unpack_row(unpack,row,source_width))!=0)return r;
		for(uint32_t x=0;x<source_width;x++)line[across->map[x]]+=row[x];
	}
	for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<width;x++){
		uint32_t area=(uint32_t)across->counts[x]*down->counts[y];
		coverage[(size_t)y*width+x]=(uint8_t)((sums[(size_t)y*width+x]+area/2)/area);
	}
	return 0;
}

int bootlogo_masks_build(bootlogo_masks*masks,const uint8_t*data,uint64_t length,uint32_t height){
	uint32_t source_width,source_height,count,width;
	bootlogo_axis across={0},down={0};
	const uint8_t*packed;
	uint32_t*sums=NULL;
	uint8_t*row=NULL;
	uint64_t offset;
	int r=0;
	if(!masks||!data||!height)return EINVAL;
	memset(masks,0,sizeof(*masks));
	if(length<BOOTLOGO_HEADER||memcmp(data,"AUXLOGO2",8))return EINVAL;
	source_width=bootlogo_read32(data+8),source_height=bootlogo_read32(data+12),count=bootlogo_read32(data+16);
	if(!source_width||source_width>16384||source_height<16||source_height>4096)return EINVAL;
	if(!count||count>BOOTLOGO_MAX_LAYERS||length<BOOTLOGO_HEADER+(uint64_t)count*8U)return EINVAL;
	/* Never sampled up here: a larger artwork scales the masks when it is drawn. */
	if(height>source_height)height=source_height;
	width=(uint32_t)(((uint64_t)source_width*height+source_height/2)/source_height);
	if(!width)width=1;
	if((r=bootlogo_axis_make(&across,source_width,width))!=0||(r=bootlogo_axis_make(&down,source_height,height))!=0)goto done;
	sums=malloc((size_t)width*height*sizeof(*sums));
	row=malloc(source_width);
	if(!sums||!row){
		r=ENOMEM;
		goto done;
	}
	masks->width=width,masks->height=height;
	offset=BOOTLOGO_HEADER+(uint64_t)count*8U;
	packed=data+offset;
	for(uint32_t i=0;i<count;i++){
		uint32_t layer=bootlogo_read32(data+BOOTLOGO_HEADER+i*8U+4U);
		bootlogo_unpack unpack;
		if(layer>length-offset){
			r=EINVAL;
			goto done;
		}
		unpack=(bootlogo_unpack){.at=packed,.end=packed+layer};
		masks->colors[i]=bootlogo_read32(data+BOOTLOGO_HEADER+i*8U);
		if(!(masks->coverage[i]=malloc((size_t)width*height))){
			r=ENOMEM;
			goto done;
		}
		masks->count=i+1U;
		r=bootlogo_mask_reduce(&unpack,masks,source_width,source_height,&across,&down,row,sums,masks->coverage[i]);
		if(r)goto done;
		packed+=layer,offset+=layer;
	}
done:
	bootlogo_axis_free(&across),bootlogo_axis_free(&down);
	free(sums),free(row);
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
static uint32_t bootlogo_sample(const uint8_t*mask,int64_t width,int64_t height,int64_t u,int64_t v){
	int64_t x,y;
	uint32_t fx,fy,p00=0,p10=0,p01=0,p11=0,upper,lower;
	u-=0x8000,v-=0x8000;
	x=u>>16,y=v>>16;
	if(x<-1||y<-1||x>=width||y>=height)return 0;
	fx=(uint32_t)(u>>8)&0xFFU,fy=(uint32_t)(v>>8)&0xFFU;
	if(y>=0){
		if(x>=0)p00=mask[y*width+x];
		if(x+1<width)p10=mask[y*width+x+1];
	}
	if(y+1<height){
		if(x>=0)p01=mask[(y+1)*width+x];
		if(x+1<width)p11=mask[(y+1)*width+x+1];
	}
	upper=p00*(256U-fx)+p10*fx;
	lower=p01*(256U-fx)+p11*fx;
	return (upper*(256U-fy)+lower*fy)>>16;
}

static uint32_t bootlogo_mix(uint32_t under,uint32_t over,uint32_t alpha){
	uint32_t out=0xFF000000U;
	for(unsigned shift=0;shift<24;shift+=8){
		uint32_t from=under>>shift&0xFFU,to=over>>shift&0xFFU;
		out|=((from*(255-alpha)+to*alpha+127)/255)<<shift;
	}
	return out;
}

/* Mask pixels per destination pixel, turned back by the angle (m = R(-a) d), and where a row starts. */
typedef struct bootlogo_walk{
	const bootlogo_art*art;
	int64_t ux;
	int64_t vx;
	int64_t uy;
	int64_t vy;
	int64_t u;
	int64_t v;
	bool visible;
}bootlogo_walk;

static void bootlogo_walk_start(bootlogo_walk*walk,const bootlogo_art*art){
	const bootlogo_masks*masks=art->masks;
	const bootlogo_pose*pose=&art->pose;
	int64_t height=masks?masks->height:0;
	int32_t cosine,sine;
	walk->art=art;
	walk->visible=masks&&masks->count&&pose->alpha&&pose->side>=(4<<16);
	if(!walk->visible)return;
	cosine=bootlogo_sine(pose->angle+BOOTLOGO_TURN/4U),sine=bootlogo_sine(pose->angle);
	walk->ux=((int64_t)cosine*height<<18)/pose->side,walk->vx=(-(int64_t)sine*height<<18)/pose->side;
	walk->uy=((int64_t)sine*height<<18)/pose->side,walk->vy=((int64_t)cosine*height<<18)/pose->side;
}

static void bootlogo_walk_row(bootlogo_walk*walk,int64_t left,int64_t y){
	const bootlogo_pose*pose=&walk->art->pose;
	const bootlogo_masks*masks=walk->art->masks;
	int64_t dy=(y<<16)+0x8000-pose->y,dx=(left<<16)+0x8000-pose->x;
	walk->u=((int64_t)masks->width<<15)+((walk->ux*dx+walk->uy*dy)>>16);
	walk->v=((int64_t)masks->height<<15)+((walk->vx*dx+walk->vy*dy)>>16);
}

void bootlogo_compose(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*arts,size_t count,uint32_t background
){
	uint32_t*scratch=NULL;
	if(!pixels||(count&&!arts))return;
	if(count>4)count=4;
	if((size_t)width<=SIZE_MAX/4U)scratch=malloc((size_t)width*4U);
	if(!scratch){
		bootlogo_compose_c(pixels,stride,left,top,width,height,arts,count,background);
		return;
	}
	for(uint32_t y=0;y<height;y++){
		uint32_t*line=pixels+(size_t)y*stride;
		gfx_bo dest={.cpu=line,.size=(size_t)width*4,.stride=(size_t)width*4,
			.width=width,.height=1,.format=FORMAT_BGRA8888,.writable=true};
		gfx_bo source=dest;
		source.cpu=scratch;
		gfx2d_op op={.dst=&dest,.cmd={.op=GFX2D_FILL,.to={0,0,width,1},.argb=background}};
		(void)gfx2d_cpu_exec(&op);
		for(size_t i=0;i<count;i++){
			bootlogo_walk walk;
			bootlogo_walk_start(&walk,&arts[i]);
			if(!walk.visible)continue;
			bootlogo_walk_row(&walk,left,top+y);
			for(size_t layer=0;layer<walk.art->masks->count;layer++){
				uint8_t*bytes=(uint8_t*)scratch;
				uint32_t color=walk.art->masks->colors[layer];
				for(uint32_t x=0;x<width;x++){
					int64_t centre=((left+x)<<16)+0x8000;
					uint32_t alpha=centre>=walk.art->pose.clip_left?
						bootlogo_sample(walk.art->masks->coverage[layer],walk.art->masks->width,
						walk.art->masks->height,walk.u,walk.v)*walk.art->pose.alpha>>8:0;
					memcpy(bytes+x*4,&color,4);
					bytes[x*4+3]=alpha;
					walk.u+=walk.ux,walk.v+=walk.vx;
				}
				op=(gfx2d_op){.src=&source,.dst=&dest,.cmd={.op=GFX2D_BLEND,
					.from={0,0,width,1},.to={0,0,width,1},.alpha=255}};
				(void)gfx2d_cpu_exec(&op);
				bootlogo_walk_row(&walk,left,top+y);
			}
		}
	}
	free(scratch);
}

void bootlogo_compose_c(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*arts,size_t count,uint32_t background
){
	bootlogo_walk walks[4];
	if(!pixels||(count&&!arts))return;
	if(count>4)count=4;
	for(size_t i=0;i<count;i++)bootlogo_walk_start(&walks[i],&arts[i]);
	for(uint32_t y=0;y<height;y++){
		uint32_t*line=pixels+(size_t)y*stride;
		for(size_t i=0;i<count;i++)if(walks[i].visible)bootlogo_walk_row(&walks[i],left,top+y);
		for(uint32_t x=0;x<width;x++){
			int64_t centre=((left+x)<<16)+0x8000;
			uint32_t out=background;
			for(size_t i=0;i<count;i++){
				bootlogo_walk*walk=&walks[i];
				const bootlogo_masks*masks=walk->art->masks;
				if(!walk->visible)continue;
				if(centre>=walk->art->pose.clip_left){
					for(size_t layer=0;layer<masks->count;layer++){
						uint32_t coverage=bootlogo_sample(masks->coverage[layer],masks->width,masks->height,walk->u,walk->v);
						if(coverage)out=bootlogo_mix(out,masks->colors[layer],coverage*walk->art->pose.alpha>>8);
					}
				}
				walk->u+=walk->ux,walk->v+=walk->vx;
			}
			line[x]=out;
		}
	}
}

int bootlogo_render_mask(
	void*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*art,size_t index
){
	bootlogo_walk walk;
	const bootlogo_masks*masks;
	uint8_t color[4];
	if(!pixels||!art||!(masks=art->masks)||index>=masks->count||stride<(size_t)width*4U)RET(EINVAL);
	CHKRET(color_gen_pixel(FORMAT_BGRA8888,color_gen_argb(
		masks->colors[index]>>24,masks->colors[index]>>16,masks->colors[index]>>8,masks->colors[index]
	),color));
	bootlogo_walk_start(&walk,art);
	for(uint32_t y=0;y<height;y++){
		uint8_t*row=(uint8_t*)pixels+(size_t)y*stride;

		if(!(y&3U))task_yield_if_safe();
		pixel_fill32(row,0,width);
		if(!walk.visible)continue;
		bootlogo_walk_row(&walk,left,top+y);
		for(uint32_t x=0;x<width;x++){
			int64_t centre=((left+x)<<16)+0x8000;
			uint32_t coverage=centre>=art->pose.clip_left?
				bootlogo_sample(masks->coverage[index],masks->width,masks->height,walk.u,walk.v):0;
			if(coverage){
				uint8_t*pixel=row+x*4;
				memcpy(pixel,color,4);
				pixel[3]=(uint32_t)coverage*art->pose.alpha>>8;
			}
			walk.u+=walk.ux,walk.v+=walk.vx;
		}
	}
	RET(0);
}

int bootlogo_render(uint32_t*pixels,uint32_t side,size_t stride,uint32_t background){
	bootlogo_masks masks;
	bootlogo_art art;
	int r;
	if(!pixels||!side||stride<side)return EINVAL;
	if((r=bootlogo_masks_build(&masks,bootlogo_data,bootlogo_data_len,side))!=0)return r;
	art=(bootlogo_art){
		.masks=&masks,
		.pose={
			.x=(int64_t)side<<15,.y=(int64_t)side<<15,
			.side=(int64_t)side<<16,.angle=0,.alpha=256,.clip_left=BOOTLOGO_NO_CLIP,
		},
	};
	bootlogo_compose(pixels,stride,0,0,side,side,&art,1,background);
	bootlogo_masks_free(&masks);
	return 0;
}
