/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/video/pixel-ops.h>

int gfx2d_validate(const gfx2d_op*op){
	const struct gfx2d_cmd*c;
	uint32_t flags=0;
	if(!op)return EINVAL;
	c=&op->cmd;
	if(c->op>=GFX2D_OP_COUNT||c->reserved)return EINVAL;
	if(!gfx_bo_rect_valid(op->dst,&c->to))return EINVAL;
	if(!op->dst->writable)return EACCES;
	if(c->op>=GFX2D_ROUND_RECT)return gfx2d_paint_validate(op);
	if(op->dst->format==FORMAT_A8||(op->src&&op->src->format==FORMAT_A8))return ENOTSUP;
	if(c->op==GFX2D_SCALE)flags=GFX2D_BILINEAR;
	if(c->op==GFX2D_BLEND)flags=GFX2D_SRC_OPAQUE|GFX2D_DST_OPAQUE|GFX2D_ZERO_PASSTHROUGH;
	if(c->op==GFX2D_ROTATE)flags=GFX2D_FLIP_H|GFX2D_FLIP_V;
	if(c->flags&~flags)return EINVAL;
	if(c->op==GFX2D_BLEND&&c->alpha>255)return EINVAL;
	if(c->op==GFX2D_FILL)return op->src?EINVAL:0;
	if(!gfx_bo_rect_valid(op->src,&c->from))return EINVAL;
	if(c->op!=GFX2D_CONVERT&&c->op!=GFX2D_BLEND&&op->src->format!=op->dst->format)return ENOTSUP;
	if(c->op==GFX2D_SCALE)return 0;
	if(c->op==GFX2D_ROTATE){
		if(c->rotation!=0&&c->rotation!=90&&c->rotation!=180&&c->rotation!=270)return EINVAL;
		if(c->rotation==90||c->rotation==270)
			return c->from.w==c->to.h&&c->from.h==c->to.w?0:EINVAL;
	}
	return c->from.w==c->to.w&&c->from.h==c->to.h?0:EINVAL;
}

static void*gfx2d_pixel(const gfx_bo*bo,uint32_t x,uint32_t y){
	return (uint8_t*)bo->cpu+y*bo->stride+x*color_format_bytes(bo->format);
}

static bool gfx2d_no_alpha(color_format fmt){
	return fmt==FORMAT_RGB565||fmt==FORMAT_BGR565||fmt==FORMAT_RGB888||fmt==FORMAT_BGR888;
}

static color gfx2d_read(const gfx_bo*bo,uint32_t x,uint32_t y){
	color c={0};
	(void)color_convert(1,1,bo->format,gfx2d_pixel(bo,x,y),FORMAT_ARGB8888,&c,NULL);
	if(gfx2d_no_alpha(bo->format))c.alpha=255;
	return c;
}

static color gfx2d_blend(color s,color d,uint32_t alpha,uint32_t flags){
	if(flags&GFX2D_SRC_OPAQUE)s.alpha=255;
	if((flags&GFX2D_ZERO_PASSTHROUGH)&&!((s.alpha*alpha+127)/255))return d;
	if(flags&GFX2D_DST_OPAQUE)d.alpha=255;
	uint32_t a=(s.alpha*alpha+127)/255,b=d.alpha*(255-a),den=a*255+b;
	color c={0};
	if(!den)return c;
	c.alpha=(den+127)/255;
	c.red=(s.red*a*255+d.red*b+den/2)/den;
	c.green=(s.green*a*255+d.green*b+den/2)/den;
	c.blue=(s.blue*a*255+d.blue*b+den/2)/den;
	return c;
}

static uint64_t gfx2d_axis(uint32_t pos,uint32_t from,uint32_t to){
	uint64_t n=(uint64_t)pos*(from-1);
	if(to<=1)return 0;
	return ((n/(to-1))<<16)+((n%(to-1))<<16)/(to-1);
}

static color gfx2d_sample(const gfx_bo*src,const struct gfx2d_rect*r,
	uint32_t x,uint32_t y,uint32_t w,uint32_t h){
	uint64_t fx=gfx2d_axis(x,r->w,w),fy=gfx2d_axis(y,r->h,h);
	uint32_t sx=fx>>16,sy=fy>>16;
	uint64_t ax=fx&65535,ay=fy&65535;
	color p[4],c;
	uint8_t*out=(uint8_t*)&c;
	p[0]=gfx2d_read(src,r->x+sx,r->y+sy);
	p[1]=gfx2d_read(src,r->x+MIN(sx+1,r->w-1),r->y+sy);
	p[2]=gfx2d_read(src,r->x+sx,r->y+MIN(sy+1,r->h-1));
	p[3]=gfx2d_read(src,r->x+MIN(sx+1,r->w-1),r->y+MIN(sy+1,r->h-1));
	for(unsigned i=0;i<4;i++){
		uint64_t top=((uint8_t*)&p[0])[i]*(65536-ax)+((uint8_t*)&p[1])[i]*ax;
		uint64_t bottom=((uint8_t*)&p[2])[i]*(65536-ax)+((uint8_t*)&p[3])[i]*ax;
		out[i]=(top*(65536-ay)+bottom*ay+(1ULL<<31))>>32;
	}
	return c;
}

static int gfx2d_alpha_byte(color_format fmt){
	switch(fmt){
		case FORMAT_ARGB8888:case FORMAT_ABGR8888:return 0;
		case FORMAT_BGRA8888:case FORMAT_RGBA8888:return 3;
		default:return -1;
	}
}

static int gfx2d_cpu_run(const gfx2d_op*op,bool fast){
	struct gfx2d_cmd c;
	gfx_bo view,*src,*dst;
	void*snapshot=NULL;
	size_t bytes;
	int r=0;
	CHKRET(gfx2d_validate(op));
	CHKRET(gfx_bo_cpu_acquire(op->src));
	CHKRET(gfx_bo_cpu_acquire(op->dst));
	if(op->cmd.op>=GFX2D_ROUND_RECT)return gfx2d_paint_exec(op);
	c=op->cmd,src=op->src,dst=op->dst;
	bytes=color_format_bytes(dst->format);
	if(src&&gfx_bo_alias(src,dst)){
		size_t row=c.from.w*color_format_bytes(src->format);
		if(!(snapshot=malloc(row*c.from.h)))return ENOMEM;
		for(uint32_t y=0;y<c.from.h;y++)
			memcpy((uint8_t*)snapshot+y*row,gfx2d_pixel(src,c.from.x,c.from.y+y),row);
		view=*src,view.cpu=snapshot,view.stride=row;
		src=&view,c.from.x=0,c.from.y=0;
	}
	for(uint32_t y=0;y<c.to.h&&!r;y++){
		uint8_t*row=gfx2d_pixel(dst,c.to.x,c.to.y+y);
		if(fast&&c.op==GFX2D_COPY){
			pixel_copy(row,gfx2d_pixel(src,c.from.x,c.from.y+y),c.to.w*bytes);
			continue;
		}
		if(fast&&c.op==GFX2D_SCALE&&!(c.flags&GFX2D_BILINEAR)&&bytes==4&&
			(c.to.w==c.from.w*2||c.from.w==c.to.w*2)){
			uint32_t sy=(uint64_t)y*c.from.h/c.to.h;
			pixel_scale32(row,gfx2d_pixel(src,c.from.x,c.from.y+sy),c.to.w,c.from.w);
			continue;
		}
		if(fast&&c.op==GFX2D_FILL&&bytes==4){
			uint32_t pixel;
			color fill=color_gen_argb(c.argb>>24,c.argb>>16,c.argb>>8,c.argb);
			r=color_gen_pixel(dst->format,fill,&pixel);
			if(r)break;
			pixel_fill32(row,pixel,c.to.w);
			continue;
		}
		if(fast&&c.op==GFX2D_BLEND&&!c.flags){
			int alpha=gfx2d_alpha_byte(dst->format);
			bool opaque=alpha>=0;
			for(uint32_t x=0;opaque&&x<c.to.w;x++)opaque=row[x*4+alpha]==255;
			if(opaque){
				pixel_blend32(row,gfx2d_pixel(src,c.from.x,c.from.y+y),c.to.w,alpha,true,c.alpha);
				continue;
			}
		}
		for(uint32_t x=0;x<c.to.w;x++){
			uint32_t sx=x,sy=y;
			void*to=gfx2d_pixel(dst,c.to.x+x,c.to.y+y);
			color pixel;
			if(c.op==GFX2D_FILL){
				pixel=color_gen_argb(c.argb>>24,c.argb>>16,c.argb>>8,c.argb);
			}else if(c.op==GFX2D_SCALE&&(c.flags&GFX2D_BILINEAR)){
				pixel=gfx2d_sample(src,&c.from,x,y,c.to.w,c.to.h);
			}else{
				if(c.op==GFX2D_SCALE){
					sx=(uint64_t)x*c.from.w/c.to.w;
					sy=(uint64_t)y*c.from.h/c.to.h;
				}else if(c.op==GFX2D_ROTATE){
					/* Flips apply in destination space after clockwise rotation. */
					uint32_t tx=c.flags&GFX2D_FLIP_H?c.to.w-1-x:x;
					uint32_t ty=c.flags&GFX2D_FLIP_V?c.to.h-1-y:y;
					switch(c.rotation){
					case 90:sx=ty,sy=c.from.h-1-tx;break;
					case 180:sx=c.from.w-1-tx,sy=c.from.h-1-ty;break;
					case 270:sx=c.from.w-1-ty,sy=tx;break;
					default:sx=tx,sy=ty;break;
					}
				}
				if(c.op!=GFX2D_BLEND&&c.op!=GFX2D_CONVERT){
					memcpy(to,gfx2d_pixel(src,c.from.x+sx,c.from.y+sy),bytes);
					continue;
				}
				if(c.op==GFX2D_CONVERT){
					color_convertor_arg arg={.add_alpha=gfx2d_no_alpha(src->format),.alpha=255};
					r=color_convert(1,1,src->format,gfx2d_pixel(src,c.from.x+sx,c.from.y+sy),
						dst->format,to,&arg);
					if(r)break;
					continue;
				}
				pixel=gfx2d_read(src,c.from.x+sx,c.from.y+sy);
				pixel=gfx2d_blend(pixel,gfx2d_read(dst,c.to.x+x,c.to.y+y),c.alpha,c.flags);
			}
			r=color_gen_pixel(dst->format,pixel,to);
			if(r)break;
		}
	}
	free(snapshot);
	return r;
}

int gfx2d_cpu_exec(const gfx2d_op*op){
	return gfx2d_cpu_run(op,true);
}

int gfx2d_cpu_exec_c(const gfx2d_op*op){
	return gfx2d_cpu_run(op,false);
}
