/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_PAINT_CASES_H
#define KERNEL_DRIVERS_GPU_ADRENO_PAINT_CASES_H

typedef struct paint_case{
	const char*name;
	uint32_t op,variant;
	color_format source,destination;
}paint_case;

static const paint_case paint_cases[]={
	{"fill",GFX2D_FILL,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"copy",GFX2D_COPY,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend",GFX2D_BLEND,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-rgba",GFX2D_BLEND,0,FORMAT_RGBA8888,FORMAT_RGBA8888},
	{"blend-convert",GFX2D_BLEND,0,FORMAT_BGRA8888,FORMAT_RGBA8888},
	{"blend-opaque-dst",GFX2D_BLEND,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-opaque-src",GFX2D_BLEND,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-zero-pass",GFX2D_BLEND,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-solid",GFX2D_BLEND,4,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-solid-rgba",GFX2D_BLEND,5,FORMAT_RGBA8888,FORMAT_RGBA8888},
	{"blend-13-wide",GFX2D_BLEND,6,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-8-wide-convert",GFX2D_BLEND,7,FORMAT_RGBA8888,FORMAT_BGRA8888},
	{"blend-5-wide-solid",GFX2D_BLEND,8,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"blend-1-wide",GFX2D_BLEND,9,FORMAT_BGRA8888,FORMAT_RGBA8888},
	{"scale",GFX2D_SCALE,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"scale-bilinear",GFX2D_SCALE,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"rotate-90",GFX2D_ROTATE,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"rotate-180-flip",GFX2D_ROTATE,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"rotate-270-flip",GFX2D_ROTATE,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"convert-rgba",GFX2D_CONVERT,0,FORMAT_RGBA8888,FORMAT_BGRA8888},
	{"convert-bgra",GFX2D_CONVERT,0,FORMAT_BGRA8888,FORMAT_RGBA8888},
	{"convert-rgb565",GFX2D_CONVERT,0,FORMAT_RGB565,FORMAT_BGRA8888},
	{"convert-bgr565",GFX2D_CONVERT,0,FORMAT_BGR565,FORMAT_BGRA8888},
	{"round-corners",GFX2D_ROUND_RECT,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-mask",GFX2D_ROUND_RECT,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-even",GFX2D_ROUND_RECT,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-square",GFX2D_ROUND_RECT,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-pill",GFX2D_ROUND_RECT,4,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-opaque",GFX2D_ROUND_RECT,5,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"round-premultiplied",GFX2D_ROUND_RECT,6,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-sides",GFX2D_BORDER,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-even",GFX2D_BORDER,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-square",GFX2D_BORDER,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-pill",GFX2D_BORDER,4,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-opaque",GFX2D_BORDER,5,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"border-premultiplied",GFX2D_BORDER,6,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"shadow-even",GFX2D_SHADOW,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"shadow-square",GFX2D_SHADOW,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"shadow-opaque",GFX2D_SHADOW,5,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"shadow",GFX2D_SHADOW,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"shadow-knockout",GFX2D_SHADOW,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"gradient-linear",GFX2D_GRADIENT,GFX2D_GRAD_LINEAR,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"gradient-radial",GFX2D_GRADIENT,GFX2D_GRAD_RADIAL,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"gradient-conical",GFX2D_GRADIENT,GFX2D_GRAD_CONICAL,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"gradient-horizontal",GFX2D_GRADIENT,GFX2D_GRAD_HORIZONTAL,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"gradient-vertical",GFX2D_GRADIENT,GFX2D_GRAD_VERTICAL,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"mask",GFX2D_MASK,0,FORMAT_A8,FORMAT_BGRA8888},
	{"mask-in",GFX2D_MASK,1,FORMAT_A8,FORMAT_BGRA8888},
	{"affine-bilinear",GFX2D_AFFINE,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"affine-nearest",GFX2D_AFFINE,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"affine-premultiplied",GFX2D_AFFINE,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"layer-opacity",GFX2D_AFFINE,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"layer-zero-opacity",GFX2D_AFFINE,4,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"triangle",GFX2D_TRIANGLE,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"line-caps",GFX2D_LINE,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"line-point",GFX2D_LINE,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-caps",GFX2D_ARC,0,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-full",GFX2D_ARC,1,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-wrap",GFX2D_ARC,2,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-large-clipped",GFX2D_ARC,3,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-large-cap",GFX2D_ARC,4,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-tiny-cap",GFX2D_ARC,5,FORMAT_BGRA8888,FORMAT_BGRA8888},
	{"arc-wide-cap",GFX2D_ARC,6,FORMAT_BGRA8888,FORMAT_BGRA8888},
};

static bool paint_case_has_source(const struct gfx2d_cmd*c){
	return gfx2d_uses_source(c->op)&&!(c->op==GFX2D_BLEND&&(c->flags&GFX2D_SRC_SOLID));
}

static void paint_case_init(const paint_case*test,struct gfx2d_cmd*c){
	const int32_t fp=65536;
	*c=(struct gfx2d_cmd){.op=test->op,.argb=0xff123456,.alpha=139,
		.from={2,3,4,3},.to={1,2,4,3}};
	if(c->op==GFX2D_BLEND){
		if(test->variant)c->flags=GFX2D_DST_OPAQUE;
		if(test->variant==2)c->flags|=GFX2D_SRC_OPAQUE;
		if(test->variant==3)c->flags|=GFX2D_ZERO_PASSTHROUGH;
		if(test->variant==4||test->variant==5||test->variant==8)c->flags|=GFX2D_SRC_SOLID,c->argb=0x9c123456;
		if(test->variant==5||test->variant==7)c->flags&=~GFX2D_DST_OPAQUE;
		/* four pixels are taken at a time: some that are left over, none, and too few */
		if(test->variant>=6){
			static const uint8_t widths[]={13,8,5,1};
			c->from.w=c->to.w=widths[test->variant-6],c->from.h=c->to.h=9;
		}
	}
	if(c->op==GFX2D_SCALE){
		c->from=(struct gfx2d_rect){1,2,5,3},c->to=(struct gfx2d_rect){2,1,9,7};
		if(test->variant)c->flags=GFX2D_BILINEAR;
	}
	if(c->op==GFX2D_ROTATE){
		c->from=(struct gfx2d_rect){1,2,3,2};
		c->rotation=(test->variant+1)*90;
		c->to=(struct gfx2d_rect){2,3,c->rotation==180?3:2,c->rotation==180?2:3};
		c->flags=test->variant==1?GFX2D_FLIP_H:test->variant==2?GFX2D_FLIP_V:0;
	}
	if(c->op<GFX2D_ROUND_RECT)return;
	c->argb=0x80402010,c->alpha=177,c->flags=GFX2D_DST_STRAIGHT;
	c->to=(struct gfx2d_rect){0,0,16,16};
	c->paint=(struct gfx2d_paint){
		.box={fp+fp/4,fp+fp/2,10*fp+fp/2,10*fp},
		.radius={fp+fp/2,2*fp,3*fp,0},.width=fp+fp/2,.sides=3,
		.point={fp,2*fp,12*fp,14*fp},
		.matrix={fp,0,0,0,fp,0},
	};
	if(c->op==GFX2D_ROUND_RECT&&test->variant==1)c->flags|=GFX2D_DESTINATION_IN;
	if((c->op==GFX2D_ROUND_RECT||c->op==GFX2D_BORDER||c->op==GFX2D_SHADOW)&&test->variant>=2){
		/* all four corners alike: 4 pixels, none, or more than half the height */
		int32_t radius=test->variant==3?0:test->variant==4?6*fp:4*fp;
		for(unsigned i=0;i<4;i++)c->paint.radius[i]=radius;
		c->paint.sides=15;
		if(test->variant==5)c->argb=0xff402010,c->alpha=255;
		/* half transparent: an opaque colour is the same premultiplied or not */
		if(test->variant==6)c->flags=0;
	}
	if(c->op==GFX2D_SHADOW){
		c->paint.blur=2*fp,c->paint.spread=fp;
		c->paint.offset[0]=-fp,c->paint.offset[1]=2*fp;
		if(test->variant==1)c->flags|=GFX2D_SHADOW_KNOCKOUT;
	}
	if(c->op==GFX2D_GRADIENT||c->op==GFX2D_TRIANGLE){
		c->paint.gradient=c->op==GFX2D_GRADIENT?test->variant:GFX2D_GRAD_HORIZONTAL;
		c->paint.stop_count=3;
		c->paint.stops[0]=(struct gfx2d_stop){0,0x40201008};
		c->paint.stops[1]=(struct gfx2d_stop){32768,0xc0c06030};
		c->paint.stops[2]=(struct gfx2d_stop){65536,0xff1234e0};
		if(test->variant==GFX2D_GRAD_RADIAL||test->variant==GFX2D_GRAD_CONICAL){
			c->paint.point[0]=8*fp,c->paint.point[1]=8*fp,c->paint.point[2]=6*fp;
		}
		c->paint.start_angle=-30*fp,c->paint.end_angle=240*fp;
	}
	if(c->op==GFX2D_MASK){
		c->from=(struct gfx2d_rect){2,3,5,4},c->to=(struct gfx2d_rect){3,4,5,4};
		if(test->variant)c->flags|=GFX2D_DESTINATION_IN;
	}
	if(c->op==GFX2D_AFFINE){
		c->from=(struct gfx2d_rect){0,0,16,16};
		c->paint.matrix[0]=58364,c->paint.matrix[1]=22222,c->paint.matrix[2]=-32768;
		c->paint.matrix[3]=-22222,c->paint.matrix[4]=58364,c->paint.matrix[5]=65536;
		c->paint.recolor=0xe02040,c->paint.recolor_alpha=93;
		if(test->variant!=1)c->flags|=GFX2D_BILINEAR;
		if(test->variant!=2)c->flags|=GFX2D_SRC_STRAIGHT;
		if(test->variant>=3){
			c->paint.matrix[0]=fp,c->paint.matrix[1]=0,c->paint.matrix[2]=-fp;
			c->paint.matrix[3]=0,c->paint.matrix[4]=fp,c->paint.matrix[5]=2*fp;
			c->paint.recolor_alpha=0,c->alpha=test->variant==3?127:0;
		}
	}
	if(c->op==GFX2D_TRIANGLE){
		c->paint.point[0]=fp+fp/4,c->paint.point[1]=2*fp+fp/4;
		c->paint.point[2]=12*fp,c->paint.point[3]=4*fp;
		c->paint.point[4]=5*fp,c->paint.point[5]=14*fp;
	}
	if(c->op==GFX2D_LINE){
		c->paint.point[0]=fp+fp/4,c->paint.point[1]=fp+fp/2;
		c->paint.point[2]=test->variant?c->paint.point[0]:12*fp+3*fp/4;
		c->paint.point[3]=test->variant?c->paint.point[1]:11*fp+fp/4;
		c->paint.width=2*fp+fp/2,c->flags|=GFX2D_ROUND_START|GFX2D_ROUND_END;
	}
	if(c->op==GFX2D_ARC){
		c->paint.point[0]=8*fp,c->paint.point[1]=8*fp,c->paint.point[2]=6*fp;
		c->paint.width=2*fp+fp/2,c->paint.start_angle=30*fp,c->paint.end_angle=300*fp;
		if(test->variant==1)c->paint.start_angle=0,c->paint.end_angle=360*fp;
		else c->flags|=GFX2D_ROUND_START|GFX2D_ROUND_END;
		if(test->variant==2)c->paint.start_angle=-60*fp,c->paint.end_angle=60*fp;
		if(test->variant==3||test->variant==4){
			c->paint.point[0]=(test->variant==3?503:359)*fp;
			c->paint.point[1]=(test->variant==3?8:-343)*fp;
			c->paint.point[2]=503*fp,c->paint.width=15*fp;
			c->paint.start_angle=135*fp,c->paint.end_angle=9*fp;
		}
		if(test->variant==5){
			c->paint.point[0]=8*fp+fp/8-256,c->paint.point[1]=8*fp+fp/8;
			c->paint.point[2]=512,c->paint.width=256;
			c->paint.start_angle=45*fp,c->paint.end_angle=90*fp;
		}
		if(test->variant==6){
			c->paint.point[0]=8*fp+fp/8+256,c->paint.point[1]=8*fp+fp/8-256;
			c->paint.point[2]=fp,c->paint.width=fp;
			c->paint.start_angle=38*fp,c->paint.end_angle=90*fp;
		}
	}
}
#endif
