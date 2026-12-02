/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/core/cmdline.h>

#define FP 65536

static uint32_t value(gfx_bo*bo,unsigned x,unsigned y){
	uint32_t c;
	memcpy(&c,(uint8_t*)bo->cpu+y*bo->stride+x*4,4);
	return c;
}

static bool guards(gfx_bo*bo){
	for(unsigned y=0;y<bo->height;y++)for(unsigned x=bo->width*4;x<bo->stride;x++)
		if(((uint8_t*)bo->cpu)[y*bo->stride+x]!=0xa5)return false;
	return true;
}

static void clear(gfx_bo*bo){
	memset(bo->cpu,0xa5,bo->size);
	for(unsigned y=0;y<bo->height;y++)memset((uint8_t*)bo->cpu+y*bo->stride,0,bo->width*4);
}

static bool run(gfx2d_op*op){return !gfx2d_cpu_exec(op)&&guards(op->dst);}

void test_gfx2d_paint(void){
	gfx_bo*dst=NULL,*src=NULL,*mask=NULL,*reference=NULL;
	int r=gfx_bo_create(8,8,36,FORMAT_BGRA8888,&dst);
	if(!r)r=gfx_bo_create(8,8,36,FORMAT_BGRA8888,&src);
	if(!r)r=gfx_bo_create(8,8,9,FORMAT_A8,&mask);
	if(!r)r=gfx_bo_create(8,8,36,FORMAT_BGRA8888,&reference);
	check(!r,"gfx2d paint allocates padded color and A8 buffers");
	if(r)goto out;
	gfx2d_op op={.dst=dst,.cmd={.op=GFX2D_ROUND_RECT,.to={0,0,8,8},.argb=0xffff0000,.alpha=255,
		.paint={.box={1*FP,1*FP,6*FP,6*FP}}}};
	clear(dst);
	check(run(&op)&&value(dst,1,1)==0xffff0000&&!value(dst,0,0)&&value(dst,6,6)==0xffff0000,
		"gfx2d round rectangle keeps original geometry inside a larger clip");
	op.cmd.argb=0x80800000,op.cmd.alpha=128;
	clear(dst);
	check(run(&op)&&value(dst,3,3)==0x40400000,"gfx2d premultiplied source and global opacity multiply once");
	op.cmd.flags=GFX2D_DST_STRAIGHT;
	clear(dst);
	check(run(&op)&&value(dst,3,3)==0x40ff0000,"gfx2d straight destination converts after source-over");
	op.cmd.alpha=0;
	uint32_t translucent=0x17015731;
	memcpy((uint8_t*)dst->cpu+3*dst->stride+3*4,&translucent,4);
	check(run(&op)&&value(dst,3,3)==translucent,"gfx2d zero opacity preserves straight-alpha destination bytes");
	op.cmd.flags=0,op.cmd.argb=0xffffffff,op.cmd.alpha=255;
	for(unsigned i=0;i<4;i++)op.cmd.paint.radius[i]=3*FP;
	clear(dst);
	check(run(&op)&&value(dst,1,1)==0&&value(dst,2,1)>0&&value(dst,3,3)==0xffffffff,
		"gfx2d corner coverage is fractional and leaves the center opaque");
	op.cmd.paint.radius[0]=0;
	clear(dst);
	check(run(&op)&&value(dst,1,1)==0xffffffff&&!value(dst,6,1),"gfx2d radii are independent per corner");
	for(unsigned i=0;i<4;i++)op.cmd.paint.radius[i]=0;
	op.cmd.op=GFX2D_BORDER,op.cmd.paint.width=FP,op.cmd.paint.sides=15;
	clear(dst);
	check(run(&op)&&value(dst,1,1)==0xffffffff&&!value(dst,2,2)&&value(dst,6,3)==0xffffffff,
		"gfx2d border subtracts the inner rectangle");
	op.cmd.paint.sides=GFX2D_BORDER_TOP;
	clear(dst);
	check(run(&op)&&value(dst,3,1)==0xffffffff&&!value(dst,1,3),"gfx2d border respects selected sides");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_SHADOW,.to={0,0,8,8},.argb=0xffffffff,.alpha=255,
		.paint={.box={2*FP,2*FP,FP,FP},.blur=FP,.offset={FP,0}}};
	clear(dst);
	check(run(&op)&&value(dst,3,2)==0x1c1c1c1c&&value(dst,2,1)==0x1c1c1c1c&&
		!value(dst,1,2)&&!value(dst,5,2),"gfx2d separable shadow has the golden 3x3 box kernel and offset");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_GRADIENT,.to={0,0,8,8},.alpha=255,
		.paint={.box={0,0,8*FP,8*FP},.gradient=GFX2D_GRAD_LINEAR,.stop_count=2,
			.point={FP/2,FP/2,2*FP+FP/2,FP/2},.stops={{0,0xff000000},{65536,0xffffffff}}}};
	clear(dst);
	check(run(&op)&&value(dst,0,0)==0xff000000&&value(dst,1,0)==0xff808080&&value(dst,2,0)==0xffffffff,
		"gfx2d linear gradient matches both endpoints and rounded midpoint");
	op.cmd.paint.gradient=GFX2D_GRAD_RADIAL,op.cmd.paint.point[2]=2*FP;
	clear(dst);
	check(run(&op)&&value(dst,0,0)==0xff000000&&value(dst,2,0)==0xffffffff,
		"gfx2d radial gradient measures distance from the supplied center");
	op.cmd.paint.gradient=GFX2D_GRAD_CONICAL,op.cmd.paint.end_angle=360*FP;
	op.cmd.paint.point[0]=3*FP+FP/2,op.cmd.paint.point[1]=3*FP+FP/2;
	clear(dst);
	uint32_t quarter;
	bool conical=run(&op);
	quarter=value(dst,3,5)&255;
	check(conical&&value(dst,5,3)==0xff000000&&quarter>=63&&quarter<=65,
		"gfx2d conical gradient turns clockwise with at most one channel unit error");
	op.cmd.paint.start_angle=350*FP,op.cmd.paint.end_angle=10*FP;
	clear(dst);
	check(run(&op)&&value(dst,5,3)==0xff808080,"gfx2d conical gradient wraps its sweep across zero degrees");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_MASK,.from={0,0,8,8},.to={0,0,8,8},.argb=0xff00ff00,.alpha=255};
	op.src=mask;
	memset(mask->cpu,128,mask->size);
	clear(dst);
	check(run(&op)&&value(dst,2,2)==0x80008000,"gfx2d A8 coverage blit colors glyph masks with premultiplied alpha");
	op.src=src;
	clear(src),clear(dst);
	uint32_t red=0x80ff0000;
	memcpy(src->cpu,&red,4);
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_AFFINE,.flags=GFX2D_SRC_STRAIGHT,.alpha=255,
		.from={0,0,8,8},.to={0,0,8,8},.paint={.matrix={FP,0,0,0,FP,0}}};
	check(run(&op)&&value(dst,0,0)==0x80800000&&!value(dst,1,0),"gfx2d affine identity premultiplies straight texels before sampling");
	op.cmd.flags|=GFX2D_DST_STRAIGHT,op.cmd.alpha=127;
	clear(dst);
	check(run(&op)&&value(dst,0,0)==0x40ff0000&&!value(dst,1,0),
		"gfx2d translucent layers multiply image alpha and global opacity once");
	op.cmd.alpha=0;
	check(run(&op)&&value(dst,0,0)==0x40ff0000,
		"gfx2d zero-opacity layers preserve straight destination pixels");
	op.cmd.flags=GFX2D_SRC_STRAIGHT,op.cmd.alpha=255;
	op.cmd.flags|=GFX2D_BILINEAR,op.cmd.paint.matrix[2]=-FP/2;
	clear(dst);
	check(run(&op)&&value(dst,0,0)==0x40400000&&value(dst,1,0)==0x40400000,
		"gfx2d affine bilinear sampling blends against transparent image boundaries");
	op.cmd.flags=GFX2D_SRC_STRAIGHT,op.cmd.paint.matrix[2]=0;
	op.cmd.paint.recolor=0x0000ff,op.cmd.paint.recolor_alpha=255;
	clear(dst);
	check(run(&op)&&value(dst,0,0)==0x80000080,"gfx2d affine recolor keeps sampled alpha");
	op.cmd.paint.recolor_alpha=0,op.cmd.paint.matrix[2]=-FP;
	op.cmd.flags=0,op.src=dst;
	clear(dst);
	uint32_t white=0xffffffff;
	memcpy(dst->cpu,&white,4);
	check(run(&op)&&value(dst,0,0)==white&&value(dst,1,0)==white&&!value(dst,2,0),
		"gfx2d affine aliases snapshot source pixels before destination writes");
	op.src=NULL;
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_TRIANGLE,.to={0,0,8,8},.argb=0xffffffff,.alpha=255,
		.paint={.point={FP,FP,7*FP,FP,FP,7*FP}}};
	clear(dst);
	bool triangle=run(&op)&&value(dst,1,1)==0xffffffff&&!value(dst,7,7);
	memcpy(reference->cpu,dst->cpu,dst->size);
	op.cmd.paint.point[0]=7*FP,op.cmd.paint.point[1]=FP;
	op.cmd.paint.point[2]=FP,op.cmd.paint.point[3]=FP;
	op.cmd.paint.point[4]=FP,op.cmd.paint.point[5]=7*FP;
	clear(dst);
	triangle&=run(&op)&&!memcmp(reference->cpu,dst->cpu,dst->size);
	check(triangle,"gfx2d triangle coverage is independent of vertex winding");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_LINE,.to={0,0,8,8},.argb=0xffffffff,.alpha=255,
		.paint={.point={2*FP,3*FP,6*FP,3*FP},.width=2*FP}};
	clear(dst);
	check(run(&op)&&value(dst,3,2)==0xffffffff&&!value(dst,1,2),"gfx2d line has the requested width and butt caps");
	op.cmd.flags=GFX2D_ROUND_START|GFX2D_ROUND_END;
	clear(dst);
	check(run(&op)&&value(dst,1,2)>0&&!value(dst,0,2),"gfx2d line round caps add fractional endpoint coverage");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_ARC,.to={0,0,8,8},.argb=0xffffffff,.alpha=255,
		.paint={.point={4*FP,4*FP,3*FP},.width=FP,.start_angle=0,.end_angle=90*FP}};
	clear(dst);
	check(run(&op)&&value(dst,6,4)>0&&!value(dst,1,4)&&!value(dst,4,1)&&!value(dst,4,4),
		"gfx2d arc keeps only the clockwise quadrant and hollow center");
	op.cmd=(struct gfx2d_cmd){.op=GFX2D_ROUND_RECT,.to={0,0,8,8},.flags=GFX2D_DESTINATION_IN,.alpha=255,
		.paint={.box={2*FP,2*FP,4*FP,4*FP}}};
	for(unsigned y=0;y<8;y++)for(unsigned x=0;x<8;x++)memcpy((uint8_t*)dst->cpu+y*dst->stride+x*4,&red,4);
	check(run(&op)&&value(dst,3,3)==red&&!value(dst,0,0),"gfx2d destination-in clears pixels outside the mask");
	op.cmd.paint.reserved[0]=1;
	check(gfx2d_cpu_exec(&op)==EINVAL,"gfx2d rejects unknown paint payload fields");
	op.cmd.paint.reserved[0]=0,op.cmd.op=GFX2D_OP_COUNT;
	check(gfx2d_cpu_exec(&op)==EINVAL,"gfx2d rejects unknown opcodes before writing");
	op.cmd.op=GFX2D_MASK,op.src=mask,op.cmd.from=(struct gfx2d_rect){7,7,8,8};
	check(gfx2d_cpu_exec(&op)==EINVAL,"gfx2d rejects coverage source overruns");
	if(cmdline_lookup("gfx2d_gpu_selftest")>=0){
		unsigned rendered=0;
		bool same=true;
		for(unsigned opcode=GFX2D_ROUND_RECT;opcode<GFX2D_OP_COUNT;opcode++){
			op=(gfx2d_op){.dst=dst,.cmd={.op=opcode,.to={0,0,8,8},.alpha=255,.argb=0xff315781,
				.from={0,0,8,8},.paint={.box={FP,FP,6*FP,6*FP},.width=FP,.blur=FP,.sides=15,
					.point={4*FP,4*FP,3*FP,FP,FP,6*FP},.end_angle=180*FP,
					.matrix={FP,0,0,0,FP,0}}}};
			if(opcode==GFX2D_MASK)op.src=mask;
			if(opcode==GFX2D_AFFINE)op.src=src;
			if(opcode==GFX2D_GRADIENT){
				op.cmd.paint.gradient=GFX2D_GRAD_HORIZONTAL,op.cmd.paint.stop_count=2;
				op.cmd.paint.stops[0]=(struct gfx2d_stop){0,0xff000000};
				op.cmd.paint.stops[1]=(struct gfx2d_stop){65536,0xffffffff};
			}
			clear(dst),clear(reference);
			gfx2d_op ref=op;ref.dst=reference;
			bool hardware=false;
			int expected=gfx2d_cpu_exec(&ref),actual=gfx2d_execute_counted(&op,&hardware);
			if(hardware)rendered++,same&=!expected&&!actual&&!memcmp(dst->cpu,reference->cpu,dst->size);
		}
		log_debug("gfx2d GPU oracle: %u/%u paint opcodes accelerated",rendered,GFX2D_OP_COUNT-GFX2D_ROUND_RECT);
		check(same&&rendered==GFX2D_OP_COUNT-GFX2D_ROUND_RECT,
			"gfx2d GPU renders every paint opcode and matches the CPU oracle");
	}
out:
	gfx_bo_put(dst),gfx_bo_put(src),gfx_bo_put(mask),gfx_bo_put(reference);
}
