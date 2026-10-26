/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/display/gfx2d.h>

#define FP 65536
#define LIMIT (16384*FP)

static uint32_t mul255(uint32_t a,uint32_t b){return (a*b+127)/255;}

static bool premul(uint32_t c){
	unsigned a=c>>24;
	return ((c>>16)&255)<=a&&((c>>8)&255)<=a&&(c&255)<=a;
}

int gfx2d_paint_validate(const gfx2d_op*op){
	if(!op)return EINVAL;
	const struct gfx2d_cmd*c=&op->cmd;
	const struct gfx2d_paint*p=&c->paint;
	uint32_t flags=GFX2D_DST_STRAIGHT;
	if(c->op==GFX2D_ROUND_RECT||c->op==GFX2D_MASK)flags|=GFX2D_DESTINATION_IN;
	if(!gfx_bo_rect_valid(op->dst,&c->to))return EINVAL;
	if(op->dst->format!=FORMAT_BGRA8888)return ENOTSUP;
	if(op->dst->width>16384||op->dst->height>16384)return EINVAL;
	if((uint64_t)c->to.x+c->to.w>16384U||(uint64_t)c->to.y+c->to.h>16384U)return EINVAL;
	if(c->op==GFX2D_AFFINE)flags|=GFX2D_SRC_STRAIGHT|GFX2D_BILINEAR;
	if(c->op==GFX2D_LINE||c->op==GFX2D_ARC)flags|=GFX2D_ROUND_START|GFX2D_ROUND_END;
	if(c->op==GFX2D_SHADOW)flags|=GFX2D_SHADOW_KNOCKOUT;
	if(c->flags&~flags||c->alpha>255||!premul(c->argb)||p->recolor_alpha>255)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(p->reserved);i++)if(p->reserved[i])return EINVAL;
	for(unsigned i=0;i<4;i++){
		if(p->box[i]<-LIMIT||p->box[i]>LIMIT||p->radius[i]<0||p->radius[i]>LIMIT)return EINVAL;
	}
	for(unsigned i=0;i<6;i++)if(p->point[i]<-LIMIT||p->point[i]>LIMIT)return EINVAL;
	if(p->box[2]<0||p->box[3]<0||p->width<0||p->width>LIMIT||
		p->blur<0||p->blur>32*FP||p->spread<-LIMIT||p->spread>LIMIT||
		p->offset[0]<-LIMIT||p->offset[0]>LIMIT||p->offset[1]<-LIMIT||p->offset[1]>LIMIT||
		p->sides&~15U||p->gradient>GFX2D_GRAD_VERTICAL||p->stop_count>GFX2D_MAX_STOPS)return EINVAL;
	if(p->gradient&&!p->stop_count)return EINVAL;
	for(unsigned i=0;i<p->stop_count;i++)
		if(p->stops[i].position>65536||!premul(p->stops[i].argb)||
			(i&&p->stops[i].position<p->stops[i-1].position))return EINVAL;
	if(p->start_angle<-360*FP||p->start_angle>360*FP||
		p->end_angle<-360*FP||p->end_angle>720*FP)return EINVAL;
	if((c->op==GFX2D_ARC||p->gradient==GFX2D_GRAD_RADIAL)&&p->point[2]<=0)return EINVAL;
	if(c->op==GFX2D_SHADOW){
		unsigned r=(p->blur+65535)/65536;
		if((uint64_t)(c->to.w+r*2)*(c->to.h+r*2)>GFX2D_MAX_SIZE/2)return E2BIG;
	}
	if(gfx2d_uses_source(c->op)){
		const gfx_bo*s=op->src;
		if(!s||s->format!=(c->op==GFX2D_MASK?FORMAT_A8:FORMAT_BGRA8888))return ENOTSUP;
		if(!gfx_bo_rect_valid(s,&c->from)||s->width>16384||s->height>16384||
			(uint64_t)c->from.x+c->from.w>16384U||(uint64_t)c->from.y+c->from.h>16384U)return EINVAL;
		if(c->op==GFX2D_MASK&&(c->from.w!=c->to.w||c->from.h!=c->to.h))return EINVAL;
	}else if(op->src||c->src)return EINVAL;
	return 0;
}

static uint64_t root(uint64_t n){
	uint64_t r=0,b=1ULL<<62;
	while(b>n)b>>=2;
	while(b){
		if(n>=r+b)n-=r+b,r=(r>>1)+b;
		else r>>=1;
		b>>=2;
	}
	return r;
}

static int32_t angle(int64_t x,int64_t y){
	static const int32_t table[]={2949120,1740967,919879,466945,234379,117304,
		58666,29335,14668,7334,3667,1833,917,458,229,115};
	int32_t a=0;
	if(!x&&!y)return 0;
	x*=65536,y*=65536;
	if(x<0)x=-x,y=-y,a=180*FP;
	for(unsigned i=0;i<ARRAY_SIZE(table);i++){
		int64_t old=x;
		if(y>0)x+=y>>i,y-=old>>i,a+=table[i];
		else if(y<0)x-=y>>i,y+=old>>i,a-=table[i];
	}
	a%=360*FP;
	return a<0?a+360*FP:a;
}

static int32_t norm(int32_t a){a%=360*FP;return a<0?a+360*FP:a;}

void gfx2d_arc_cap(const struct gfx2d_paint*p,unsigned end,int32_t point[2]){
	int64_t outer=p->point[2]/256,inner=MAX(0,outer-p->width/256),radius=(outer+inner)/2;
	int32_t target=norm(end?p->end_angle:p->start_angle),quadrant=target/(90*FP),q=target%(90*FP);
	int64_t lo=0,hi=radius;
	while(lo<hi){
		int64_t mx=(lo+hi)/2,my=root(radius*radius-mx*mx);
		if(angle(mx,my)>q)lo=mx+1;else hi=mx;
	}
	int64_t ex=lo,ey=root(radius*radius-ex*ex),tx=ex;
	if(quadrant==1)ex=-ey,ey=tx;
	if(quadrant==2)ex=-ex,ey=-ey;
	if(quadrant==3)ex=ey,ey=-tx;
	point[0]=ex,point[1]=ey;
}

static bool rounded(const struct gfx2d_paint*p,int64_t x,int64_t y,int64_t inset,bool shadow){
	int64_t left=p->box[0]/256,top=p->box[1]/256;
	int64_t w=p->box[2]/256,h=p->box[3]/256;
	if(shadow){
		left+=((int64_t)p->offset[0]-p->spread)/256;
		top+=((int64_t)p->offset[1]-p->spread)/256;
		w+=2*(int64_t)p->spread/256,h+=2*(int64_t)p->spread/256;
	}
	unsigned sides=inset?p->sides:15;
	if(sides&GFX2D_BORDER_LEFT)left+=inset,w-=inset;
	if(sides&GFX2D_BORDER_TOP)top+=inset,h-=inset;
	if(sides&GFX2D_BORDER_RIGHT)w-=inset;
	if(sides&GFX2D_BORDER_BOTTOM)h-=inset;
	x-=left,y-=top;
	if(w<=0||h<=0||x<0||y<0||x>=w||y>=h)return false;
	unsigned corner=y<h/2?(x<w/2?0:1):(x<w/2?3:2);
	int64_t r=p->radius[corner]/256-inset;
	if(shadow)r+=p->spread/256;
	r=MAX(0,MIN(r,MIN(w,h)/2));
	int64_t dx=x<r?r-x:(x>w-r?x-(w-r):0);
	int64_t dy=y<r?r-y:(y>h-r?y-(h-r):0);
	return dx*dx+dy*dy<=r*r;
}

static bool hit(const struct gfx2d_cmd*c,int64_t x,int64_t y){
	const struct gfx2d_paint*p=&c->paint;
	if(c->op==GFX2D_ROUND_RECT||c->op==GFX2D_GRADIENT||c->op==GFX2D_BORDER)
		return rounded(p,x,y,0,false)&&
			(c->op!=GFX2D_BORDER||!rounded(p,x,y,p->width/256,false));
	if(c->op==GFX2D_TRIANGLE){
		int sign=0;
		int64_t area=(int64_t)(p->point[2]/256-p->point[0]/256)*(p->point[5]/256-p->point[1]/256)-
			(int64_t)(p->point[3]/256-p->point[1]/256)*(p->point[4]/256-p->point[0]/256);
		if(!area)return false;
		for(unsigned i=0;i<3;i++){
			unsigned j=(i+1)%3;
			int64_t dx=p->point[j*2]/256-p->point[i*2]/256;
			int64_t dy=p->point[j*2+1]/256-p->point[i*2+1]/256;
			int64_t cross=dx*(y-p->point[i*2+1]/256)-dy*(x-p->point[i*2]/256);
			if(!cross){
				if(area<0)dx=-dx,dy=-dy;
				if(!(dy<0||(!dy&&dx>0)))return false;
			}else if(sign&&sign!=(cross>0?1:-1))return false;
			else sign=cross>0?1:-1;
		}
		return true;
	}
	if(c->op==GFX2D_LINE){
		if(!p->width)return false;
		int64_t dx=p->point[2]/256-p->point[0]/256,dy=p->point[3]/256-p->point[1]/256;
		int64_t px=x-p->point[0]/256,py=y-p->point[1]/256;
		int64_t len=dx*dx+dy*dy,dot=px*dx+py*dy,r=p->width/512;
		if(!len)return (c->flags&(GFX2D_ROUND_START|GFX2D_ROUND_END))&&px*px+py*py<=r*r;
		if(dot<0)return (c->flags&GFX2D_ROUND_START)&&px*px+py*py<=r*r;
		if(dot>len){px-=dx,py-=dy;return (c->flags&GFX2D_ROUND_END)&&px*px+py*py<=r*r;}
		int64_t cross=px*dy-py*dx;
		return (uint64_t)(cross<0?-cross:cross)<=(uint64_t)r*root(len);
	}
	if(c->op==GFX2D_ARC){
		if(!p->width||p->start_angle==p->end_angle)return false;
		int64_t dx=x-p->point[0]/256,dy=y-p->point[1]/256;
		int64_t outer=p->point[2]/256,inner=MAX(0,outer-p->width/256);
		int64_t d=dx*dx+dy*dy;
		int32_t sweep=p->end_angle-p->start_angle;
		if(sweep>=360*FP||sweep<=-360*FP)return d<=outer*outer&&d>=inner*inner;
		sweep=norm(sweep);
		int32_t a=angle(dx,dy),start=norm(p->start_angle),rel=norm(a-start);
		if(rel<=sweep&&d<=outer*outer&&d>=inner*inner)return true;
		/* A round endpoint is a disk around the arc's centerline. */
		if(c->flags&(GFX2D_ROUND_START|GFX2D_ROUND_END)){
			int64_t cap=(outer-inner)/2;
			for(unsigned end=0;end<2;end++){
				if(!(c->flags&(end?GFX2D_ROUND_END:GFX2D_ROUND_START)))continue;
				int32_t point[2];
				gfx2d_arc_cap(p,end,point);
				int64_t px=dx-point[0],py=dy-point[1];
				if(px*px+py*py<=cap*cap)return true;
			}
		}
	}
	return false;
}

static unsigned coverage(const struct gfx2d_cmd*c,unsigned x,unsigned y){
	unsigned n=0;
	for(unsigned sy=32;sy<256;sy+=64)for(unsigned sx=32;sx<256;sx+=64)
		n+=hit(c,(int64_t)x*256+sx,(int64_t)y*256+sy);
	return (n*255+8)/16;
}

static uint32_t gradient(const struct gfx2d_cmd*c,unsigned x,unsigned y){
	const struct gfx2d_paint*p=&c->paint;
	if(!p->gradient)return c->argb;
	int64_t dx=(int64_t)x*256+128-p->point[0]/256;
	int64_t dy=(int64_t)y*256+128-p->point[1]/256,t=0;
	if(p->gradient==GFX2D_GRAD_HORIZONTAL||p->gradient==GFX2D_GRAD_VERTICAL){
		unsigned axis=p->gradient==GFX2D_GRAD_HORIZONTAL?0:1;
		int64_t size=(int64_t)p->box[axis+2]-FP;
		if(size>0)t=(((int64_t)(axis?y:x)*FP)-p->box[axis])*65536/size;
	}else if(p->gradient==GFX2D_GRAD_LINEAR){
		int64_t vx=p->point[2]/256-p->point[0]/256,vy=p->point[3]/256-p->point[1]/256;
		int64_t len=vx*vx+vy*vy;
		if(len)t=(dx*vx+dy*vy)*65536/len;
	}else if(p->gradient==GFX2D_GRAD_RADIAL)t=root(dx*dx+dy*dy)*65536/(p->point[2]/256?:1);
	else{
		int32_t sweep=p->end_angle-p->start_angle;
		if(sweep<=0)sweep=norm(sweep);
		if(sweep)t=(int64_t)norm(angle(dx,dy)-p->start_angle)*65536/sweep;
	}
	t=MAX(0,MIN(t,65536));
	unsigned i=0;
	while(i+1<p->stop_count&&t>=p->stops[i+1].position)i++;
	if(t<=p->stops[i].position||i+1==p->stop_count)return p->stops[i].argb;
	uint32_t a=p->stops[i].argb,b=p->stops[i+1].argb,result=0;
	unsigned span=p->stops[i+1].position-p->stops[i].position;
	unsigned pos=t-p->stops[i].position;
	for(unsigned shift=0;shift<32;shift+=8)
		result|=((((a>>shift)&255)*(span-pos)+((b>>shift)&255)*pos+span/2)/span)<<shift;
	return result;
}

static uint32_t load(const gfx_bo*bo,unsigned x,unsigned y){
	uint32_t c;
	memcpy(&c,(uint8_t*)bo->cpu+y*bo->stride+x*4,4);
	return c;
}

static uint32_t multiply(uint32_t c,unsigned alpha){
	uint32_t out=0;
	for(unsigned shift=0;shift<32;shift+=8)out|=mul255((c>>shift)&255,alpha)<<shift;
	return out;
}

static uint32_t to_premul(uint32_t c){
	return (c&0xff000000U)|(multiply(c,c>>24)&0xffffffU);
}

static void over(const gfx2d_op*op,unsigned x,unsigned y,uint32_t s,unsigned cov){
	const struct gfx2d_cmd*c=&op->cmd;
	uint32_t d=load(op->dst,x,y),out=0;
	bool straight=c->flags&GFX2D_DST_STRAIGHT;
	if(c->flags&GFX2D_DESTINATION_IN){
		unsigned a=mul255(cov,c->alpha);
		out=straight?(d&0xffffffU)|(mul255(d>>24,a)<<24):multiply(d,a);
		memcpy((uint8_t*)op->dst->cpu+y*op->dst->stride+x*4,&out,4);
		return;
	}
	if(!cov||!c->alpha||!(s>>24))return;
	s=multiply(s,mul255(cov,c->alpha));
	if(straight)d=to_premul(d);
	unsigned inv=255-(s>>24);
	for(unsigned shift=0;shift<32;shift+=8)
		out|=MIN(255,((s>>shift)&255)+mul255((d>>shift)&255,inv))<<shift;
	if(straight){
		unsigned a=out>>24;
		uint32_t rgb=0;
		for(unsigned shift=0;shift<24;shift+=8)rgb|=(a?MIN(255,(((out>>shift)&255)*255+a/2)/a):0)<<shift;
		out=(out&0xff000000U)|rgb;
	}
	memcpy((uint8_t*)op->dst->cpu+y*op->dst->stride+x*4,&out,4);
}

static uint32_t texel(const gfx2d_op*op,int64_t x,int64_t y){
	const struct gfx2d_rect*r=&op->cmd.from;
	if(x<r->x||y<r->y||x>=(int64_t)r->x+r->w||y>=(int64_t)r->y+r->h)return 0;
	uint32_t c=load(op->src,x,y);
	return op->cmd.flags&GFX2D_SRC_STRAIGHT?to_premul(c):c;
}

static uint32_t image(const gfx2d_op*op,unsigned x,unsigned y){
	const struct gfx2d_paint*p=&op->cmd.paint;
	int64_t cx=(int64_t)x*FP+FP/2,cy=(int64_t)y*FP+FP/2;
	int64_t sx=((int64_t)p->matrix[0]*cx+(int64_t)p->matrix[1]*cy)/FP+p->matrix[2];
	int64_t sy=((int64_t)p->matrix[3]*cx+(int64_t)p->matrix[4]*cy)/FP+p->matrix[5];
	uint32_t out=0;
	if(!(op->cmd.flags&GFX2D_BILINEAR))out=texel(op,sx>>16,sy>>16);
	else{
		sx-=FP/2,sy-=FP/2;
		int64_t ix=sx>>16,iy=sy>>16;
		unsigned ax=sx&65535,ay=sy&65535;
		uint32_t s[4]={texel(op,ix,iy),texel(op,ix+1,iy),texel(op,ix,iy+1),texel(op,ix+1,iy+1)};
		for(unsigned shift=0;shift<32;shift+=8){
			uint64_t top=((s[0]>>shift)&255)*(65536-ax)+((s[1]>>shift)&255)*ax;
			uint64_t bottom=((s[2]>>shift)&255)*(65536-ax)+((s[3]>>shift)&255)*ax;
			out|=((top*(65536-ay)+bottom*ay+(1ULL<<31))>>32)<<shift;
		}
	}
	unsigned a=out>>24,recolor=p->recolor_alpha;
	if(recolor)for(unsigned shift=0;shift<24;shift+=8){
		unsigned value=(((out>>shift)&255)*(255-recolor)+mul255((p->recolor>>shift)&255,a)*recolor+127)/255;
		out=(out&~(255U<<shift))|(value<<shift);
	}
	return out;
}

static int shadow(const gfx2d_op*op){
	const struct gfx2d_cmd*c=&op->cmd;
	unsigned radius=(c->paint.blur+65535)/65536,kernel=radius*2+1;
	unsigned w=c->to.w+radius*2,h=c->to.h+radius*2;
	if((uint64_t)w*h>GFX2D_MAX_SIZE/2)return E2BIG;
	uint8_t*a=malloc((size_t)w*h),*b=malloc((size_t)w*h);
	if(!a||!b){free(a);free(b);return ENOMEM;}
	for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
		unsigned n=0;
		for(unsigned sy=32;sy<256;sy+=64)for(unsigned sx=32;sx<256;sx+=64)
			n+=rounded(&c->paint,((int64_t)c->to.x+x-radius)*256+sx,
				((int64_t)c->to.y+y-radius)*256+sy,0,true);
		a[y*w+x]=(n*255+8)/16;
	}
	for(unsigned y=0;y<h;y++){
		unsigned sum=0;
		for(unsigned x=0;x<kernel;x++)sum+=a[y*w+x];
		for(unsigned x=0;x<c->to.w;x++){
			b[y*w+x+radius]=(sum+kernel/2)/kernel;
			if(x+1<c->to.w)sum+=a[y*w+x+kernel],sum-=a[y*w+x];
		}
	}
	for(unsigned x=0;x<c->to.w;x++){
		unsigned sum=0;
		for(unsigned y=0;y<kernel;y++)sum+=b[y*w+x+radius];
		for(unsigned y=0;y<c->to.h;y++){
			unsigned cov=(sum+kernel/2)/kernel,dx=c->to.x+x,dy=c->to.y+y;
			if(c->flags&GFX2D_SHADOW_KNOCKOUT){
				struct gfx2d_cmd fill=*c;
				fill.op=GFX2D_ROUND_RECT;
				cov=mul255(cov,255-coverage(&fill,dx,dy));
			}
			over(op,dx,dy,c->argb,cov);
			if(y+1<c->to.h)sum+=b[(y+kernel)*w+x+radius],sum-=b[y*w+x+radius];
		}
	}
	free(a),free(b);
	return 0;
}

int gfx2d_paint_exec(const gfx2d_op*original){
	gfx2d_op op;
	gfx_bo view;
	void*snapshot=NULL;
	int r=0;
	if(!original)return EINVAL;
	op=*original;
	if((r=gfx2d_paint_validate(&op)))return r;
	if(op.src&&gfx_bo_alias(op.src,op.dst)){
		if(!(snapshot=malloc(op.src->size)))return ENOMEM;
		memcpy(snapshot,op.src->cpu,op.src->size);
		view=*op.src,view.cpu=snapshot,op.src=&view;
	}
	const struct gfx2d_cmd*c=&op.cmd;
	if(c->op==GFX2D_SHADOW){r=shadow(&op);goto out;}
	for(unsigned y=0;y<c->to.h;y++)for(unsigned x=0;x<c->to.w;x++){
		unsigned dx=c->to.x+x,dy=c->to.y+y,cov=255;
		uint32_t color=c->argb;
		if(c->op==GFX2D_MASK)cov=((uint8_t*)op.src->cpu)[(c->from.y+y)*op.src->stride+c->from.x+x];
		else if(c->op==GFX2D_AFFINE)color=image(&op,dx,dy);
		else cov=coverage(c,dx,dy),color=gradient(c,dx,dy);
		if(cov||(c->flags&GFX2D_DESTINATION_IN))over(&op,dx,dy,color,cov);
	}
out:
	free(snapshot);
	return r;
}
