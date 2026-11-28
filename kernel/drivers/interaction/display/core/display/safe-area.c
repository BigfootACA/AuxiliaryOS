/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<limits.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/video/color.h>

static bool display_u32_range(uint32_t start,uint32_t length,uint32_t limit){
	return length&&start<=limit&&length<=limit-start;
}

void display_safe_area_clear(display_safe_area*area){
	if(area)memset(area,0,sizeof(*area));
}

bool display_safe_area_empty(const display_safe_area*area){
	if(!area)return true;
	if(area->clip.kind!=DISPLAY_CLIP_UNKNOWN)return false;
	for(size_t index=0;index<area->cutout_count;index++)
		if(area->cutouts[index].width&&area->cutouts[index].height)return false;
	for(size_t index=0;index<DISPLAY_SAFE_AREA_CORNER_COUNT;index++)
		if(area->corner_radius[index])return false;
	return true;
}

static int display_safe_area_parse_cutouts(of_node*node,display_safe_area*area){
	int count=of_count_u32(node,"cutouts");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0||!count||count%4||count/4>(int)DISPLAY_SAFE_AREA_CUTOUT_MAX)return EINVAL;
	for(int index=0;index<count/4;index++){
		display_cutout*cutout=&area->cutouts[index];
		if(of_read_u32_index(node,"cutouts",index*4,&cutout->x)||
			of_read_u32_index(node,"cutouts",index*4+1,&cutout->y)||
			of_read_u32_index(node,"cutouts",index*4+2,&cutout->width)||
			of_read_u32_index(node,"cutouts",index*4+3,&cutout->height)||
			!cutout->width||!cutout->height||
			cutout->x>UINT32_MAX-cutout->width||
			cutout->y>UINT32_MAX-cutout->height)return EINVAL;
	}
	area->cutout_count=(uint32_t)(count/4);
	return 0;
}

static int display_safe_area_parse_corners(of_node*node,display_safe_area*area){
	int count=of_count_u32(node,"rounded-corners");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count!=1&&count!=4)return EINVAL;
	for(int index=0;index<4;index++){
		int cell=count==1?0:index;
		if(of_read_u32_index(node,"rounded-corners",cell,&area->corner_radius[index]))return EINVAL;
	}
	return 0;
}

static int display_safe_area_parse_circle(of_node*node,display_safe_area*area){
	int count=of_count_u32(node,"auxiliaryos,visible-circle");
	uint32_t values[3];
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count!=3)return EINVAL;
	for(unsigned index=0;index<ARRAY_SIZE(values);index++)
		if(of_read_u32_index(node,"auxiliaryos,visible-circle",index,&values[index]))return EINVAL;
	if(!values[2])return EINVAL;
	area->clip=(struct display_clip){.kind=DISPLAY_CLIP_CIRCLE,.cx=values[0],.cy=values[1],.radius=values[2]};
	return 0;
}

int display_safe_area_parse(of_node*node,display_safe_area*area){
	int r;
	if(!node||!area)return EINVAL;
	display_safe_area_clear(area);
	if((r=display_safe_area_parse_circle(node,area))!=0)return r;
	if((r=display_safe_area_parse_cutouts(node,area))!=0)return r;
	return display_safe_area_parse_corners(node,area);
}

static bool display_safe_area_clip_valid(const struct display_clip*clip,uint32_t width,uint32_t height){
	if(!clip||!width||!height)return false;
	switch(clip->kind){
	case DISPLAY_CLIP_UNKNOWN:return true;
	case DISPLAY_CLIP_RECT:return display_u32_range(clip->x,clip->width,width)&&display_u32_range(clip->y,clip->height,height);
	case DISPLAY_CLIP_CIRCLE:return clip->radius&&clip->cx<=width&&clip->cy<=height&&clip->radius<=clip->cx&&clip->radius<=width-clip->cx&&clip->radius<=clip->cy&&clip->radius<=height-clip->cy;
	default:return false;
	}
}

int display_safe_area_validate(display_safe_area*area,uint32_t width,uint32_t height){
	if(!area||!width||!height)return EINVAL;
	if(!display_safe_area_clip_valid(&area->clip,width,height))return EINVAL;
	for(size_t index=0;index<area->cutout_count;index++){
		display_cutout*cutout=&area->cutouts[index];
		if(!display_u32_range(cutout->x,cutout->width,width)||!display_u32_range(cutout->y,cutout->height,height))return EINVAL;
	}
	for(size_t index=0;index<DISPLAY_SAFE_AREA_CORNER_COUNT;index++)
		if(area->corner_radius[index]>width||area->corner_radius[index]>height)return EINVAL;
	return 0;
}

static bool display_safe_area_corner_allowed(
	const display_safe_area*area,uint32_t width,uint32_t height,uint32_t x,uint32_t y
){
	uint64_t px=(uint64_t)x*2U+1U,py=(uint64_t)y*2U+1U;
	uint64_t radius,dx,dy;
	unsigned corner;
	if(!area)return true;
	if(x>=width||y>=height)return false;
	if(y<height/2U)corner=x<width/2U?0U:1U;
	else corner=x<width/2U?3U:2U;
	radius=area->corner_radius[corner];
	if(!radius)return true;
	if(x>=radius&&x<width-radius&&y>=radius&&y<height-radius)return true;
	dx=x<radius?(uint64_t)radius*2U-px:(px-(uint64_t)(width-radius)*2U);
	dy=y<radius?(uint64_t)radius*2U-py:(py-(uint64_t)(height-radius)*2U);
	return dx*dx+dy*dy>=(uint64_t)radius*radius*4U;
}

bool display_safe_area_pixel_allowed(
	const display_safe_area*area,uint32_t width,uint32_t height,
	uint32_t x,uint32_t y
){
	if(!width||!height||x>=width||y>=height)return false;
	if(area){
		switch(area->clip.kind){
		case DISPLAY_CLIP_RECT:
			if(x<area->clip.x||y<area->clip.y||x>=area->clip.x+area->clip.width||y>=area->clip.y+area->clip.height)return false;
		break;
		case DISPLAY_CLIP_CIRCLE:{
			int64_t dx=(int64_t)x*2+1-(int64_t)area->clip.cx*2;
			int64_t dy=(int64_t)y*2+1-(int64_t)area->clip.cy*2;
			uint64_t radius=(uint64_t)area->clip.radius*2U;
			uint64_t adx=(uint64_t)(dx<0?-dx:dx),ady=(uint64_t)(dy<0?-dy:dy);
			if(adx*adx+ady*ady>radius*radius)return false;
		}break;
		case DISPLAY_CLIP_UNKNOWN:break;
		default:return false;
		}
		if(!display_safe_area_corner_allowed(area,width,height,x,y))return false;
		for(size_t index=0;index<area->cutout_count;index++){
			const display_cutout*cutout=&area->cutouts[index];
			if(x>=cutout->x&&x<cutout->x+cutout->width&&y>=cutout->y&&y<cutout->y+cutout->height)return false;
		}
	}
	return true;
}

int display_safe_area_mask(
	const display_safe_area*safe_area,screen*output,const struct area*dirty
){
	area clipped;
	size_t bytes;
	uint8_t pixel[4];
	color black;
	if(!safe_area||!output||!dirty)return EINVAL;
	if(display_safe_area_empty(safe_area))return 0;
	clipped=*dirty,area_fix(&clipped);
	clipped.s.x=MIN(clipped.s.x,output->width);
	clipped.s.y=MIN(clipped.s.y,output->height);
	clipped.d.x=MIN(clipped.d.x,output->width);
	clipped.d.y=MIN(clipped.d.y,output->height);
	if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y)return 0;
	bytes=color_format_bytes(output->format);
	if(!bytes||bytes>sizeof(pixel))return ENOTSUP;
	black=color_gen_argb(255,0,0,0);
	if(color_gen_pixel(output->format,black,pixel)!=0)return ENOTSUP;
	for(uint64_t y=clipped.s.y;y<clipped.d.y;y++)for(uint64_t x=clipped.s.x;x<clipped.d.x;x++)
		if(!display_safe_area_pixel_allowed(safe_area,(uint32_t)output->width,(uint32_t)output->height,(uint32_t)x,(uint32_t)y))
			memcpy((uint8_t*)output->buffer+y*output->stride+x*bytes,pixel,bytes);
	return 0;
}

static bool display_safe_area_rect_allowed(
	const display_safe_area*area,uint32_t width,uint32_t height,const struct area*rect
){
	if(!rect||rect->s.x>=rect->d.x||rect->s.y>=rect->d.y||rect->d.x>width||rect->d.y>height)return false;
	return display_safe_area_pixel_allowed(area,width,height,rect->s.x,rect->s.y)&&
		display_safe_area_pixel_allowed(area,width,height,rect->d.x-1U,rect->s.y)&&
		display_safe_area_pixel_allowed(area,width,height,rect->s.x,rect->d.y-1U)&&
		display_safe_area_pixel_allowed(area,width,height,rect->d.x-1U,rect->d.y-1U);
}

int display_safe_area_content_rect(
	const display_safe_area*safe_area,uint32_t width,uint32_t height,struct area*rect
){
	area base,best={0};
	uint64_t best_area=0;
	uint32_t xs[DISPLAY_SAFE_AREA_CUTOUT_MAX*2U+2U];
	uint32_t ys[DISPLAY_SAFE_AREA_CUTOUT_MAX*2U+2U];
	size_t xcount=0,ycount=0;
	if(!safe_area||!rect||!width||!height)return EINVAL;
	if(safe_area->clip.kind==DISPLAY_CLIP_UNKNOWN)base=(area){{0,0},{width,height}};
	else if(safe_area->clip.kind==DISPLAY_CLIP_RECT)base=(area){{safe_area->clip.x,safe_area->clip.y},{safe_area->clip.x+safe_area->clip.width,safe_area->clip.y+safe_area->clip.height}};
	else if(safe_area->clip.kind==DISPLAY_CLIP_CIRCLE){
		uint64_t radius=safe_area->clip.radius,half=radius;
		while(2ULL*half*half>radius*radius)half--;
		base=(area){{safe_area->clip.cx-(uint32_t)half,safe_area->clip.cy-(uint32_t)half},{safe_area->clip.cx+(uint32_t)half,safe_area->clip.cy+(uint32_t)half}};
	}else return EINVAL;
	if(!display_safe_area_rect_allowed(safe_area,width,height,&base))base=(area){{0,0},{width,height}};
	xs[xcount++]=base.s.x;xs[xcount++]=base.d.x;
	ys[ycount++]=base.s.y;ys[ycount++]=base.d.y;
	for(size_t index=0;index<safe_area->cutout_count;index++){
		const display_cutout*cutout=&safe_area->cutouts[index];
		if(cutout->x>base.s.x&&cutout->x<base.d.x)xs[xcount++]=cutout->x;
		if(cutout->x+cutout->width>base.s.x&&cutout->x+cutout->width<base.d.x)xs[xcount++]=cutout->x+cutout->width;
		if(cutout->y>base.s.y&&cutout->y<base.d.y)ys[ycount++]=cutout->y;
		if(cutout->y+cutout->height>base.s.y&&cutout->y+cutout->height<base.d.y)ys[ycount++]=cutout->y+cutout->height;
	}
	for(size_t xi=0;xi<xcount;xi++)for(size_t xj=xi+1;xj<xcount;xj++)
		for(size_t yi=0;yi<ycount;yi++)for(size_t yj=yi+1;yj<ycount;yj++){
			area candidate={{MIN(xs[xi],xs[xj]),MIN(ys[yi],ys[yj])},{MAX(xs[xi],xs[xj]),MAX(ys[yi],ys[yj])}};
			uint64_t candidate_area;
			bool blocked=false;
			if(!display_safe_area_rect_allowed(safe_area,width,height,&candidate))continue;
			for(size_t index=0;index<safe_area->cutout_count;index++){
				const display_cutout*c=&safe_area->cutouts[index];
				if(candidate.s.x<c->x+c->width&&candidate.d.x>c->x&&candidate.s.y<c->y+c->height&&candidate.d.y>c->y){blocked=true;break;}
			}
			if(blocked)continue;
			candidate_area=(candidate.d.x-candidate.s.x)*(uint64_t)(candidate.d.y-candidate.s.y);
			if(candidate_area>best_area||(candidate_area==best_area&&candidate.s.y<best.s.y))best=candidate,best_area=candidate_area;
		}
	if(!best_area)return ENOSPC;
	*rect=best;
	return 0;
}
