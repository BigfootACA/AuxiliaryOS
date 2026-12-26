/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/safe-area.h>
#include<errno.h>
#include<int128.h>
#include<string.h>

void gui_safe_area_clear(gui_safe_area*area){
	if(area)memset(area,0,sizeof(*area));
}

bool gui_safe_area_empty(const gui_safe_area*area){
	if(!area)return true;
	if(area->clip.kind!=GUI_CLIP_UNKNOWN)return false;
	for(size_t index=0;index<area->cutout_count;index++)
		if(area->cutouts[index].width&&area->cutouts[index].height)return false;
	for(size_t index=0;index<GUI_SAFE_AREA_CORNER_COUNT;index++)
		if(area->corner_radius[index])return false;
	return true;
}

int gui_safe_area_add_cutout(
	gui_safe_area*area,uint32_t x,uint32_t y,uint32_t width,uint32_t height
){
	if(!area||!width||!height||x>UINT32_MAX-width||y>UINT32_MAX-height){
		errno=EINVAL;
		return -1;
	}
	if(area->cutout_count>=GUI_SAFE_AREA_MAX_CUTOUTS){errno=ENOSPC;return -1;}
	area->cutouts[area->cutout_count++]=(gui_cutout){
		.x=x,.y=y,.width=width,.height=height,
	};
	return 0;
}

static uint32_t gui_safe_area_max(uint32_t first,uint32_t second){
	return first>second?first:second;
}

static uint32_t gui_safe_area_corner_inset(uint32_t radius){
	uint32_t inset=radius;
	while(inset&&aux_u128_cmp(
		aux_u128_shl(aux_u128_mul64(2U*inset-1U,2U*inset-1U),1),
		aux_u128_shl(aux_u128_mul64(radius,radius),2))>0)inset--;
	return radius-inset;
}

static uint32_t gui_safe_area_circle_half(uint32_t radius){
	uint32_t half=radius;
	while(half&&aux_u128_cmp(
		aux_u128_shl(aux_u128_mul64(2U*half-1U,2U*half-1U),1),
		aux_u128_shl(aux_u128_mul64(radius,radius),2))>0)half--;
	return half;
}

static int gui_safe_area_rotate_cutout(
	const gui_cutout*cutout,uint32_t rotation,uint32_t physical_width,
	uint32_t physical_height,uint32_t logical_width,uint32_t logical_height,
	gui_safe_insets*insets
){
	uint32_t x,y,width,height,best,left,right,top,bottom;
	if((uint64_t)cutout->x+cutout->width>physical_width||
		(uint64_t)cutout->y+cutout->height>physical_height)return ERANGE;
	switch(rotation){
	case 0:
		x=cutout->x,y=cutout->y,width=cutout->width,height=cutout->height;
		break;
	case 90:
		x=physical_height-cutout->y-cutout->height;
		y=cutout->x,width=cutout->height,height=cutout->width;
		break;
	case 180:
		x=physical_width-cutout->x-cutout->width;
		y=physical_height-cutout->y-cutout->height;
		width=cutout->width,height=cutout->height;
		break;
	case 270:
		x=cutout->y,y=physical_width-cutout->x-cutout->width;
		width=cutout->height,height=cutout->width;
		break;
	default:return EINVAL;
	}
	if((uint64_t)x+width>logical_width||(uint64_t)y+height>logical_height)
		return ERANGE;
	left=x,right=logical_width-x-width;
	top=y,bottom=logical_height-y-height;
	best=top;
	if(bottom<best)best=bottom;
	if(left<best)best=left;
	if(right<best)best=right;
	if(best==top)insets->top=gui_safe_area_max(insets->top,y+height);
	else if(best==bottom)insets->bottom=gui_safe_area_max(insets->bottom,logical_height-y);
	else if(best==left)insets->left=gui_safe_area_max(insets->left,x+width);
	else insets->right=gui_safe_area_max(insets->right,logical_width-x);
	return 0;
}

static void gui_safe_area_rotate_corners(
	const gui_safe_area*area,uint32_t rotation,uint32_t physical_width,
	uint32_t physical_height,uint32_t logical_width,uint32_t logical_height,
	gui_safe_insets*insets
){
	uint32_t corner_left,corner_right,corner_top,corner_bottom;
	(void)physical_width;(void)physical_height;(void)logical_width;(void)logical_height;
	corner_left=gui_safe_area_max(
		gui_safe_area_corner_inset(area->corner_radius[0]),
		gui_safe_area_corner_inset(area->corner_radius[3])
	);
	corner_top=gui_safe_area_max(
		gui_safe_area_corner_inset(area->corner_radius[0]),
		gui_safe_area_corner_inset(area->corner_radius[1])
	);
	corner_right=gui_safe_area_max(
		gui_safe_area_corner_inset(area->corner_radius[1]),
		gui_safe_area_corner_inset(area->corner_radius[2])
	);
	corner_bottom=gui_safe_area_max(
		gui_safe_area_corner_inset(area->corner_radius[2]),
		gui_safe_area_corner_inset(area->corner_radius[3])
	);
	switch(rotation){
	case 0:
		insets->left=gui_safe_area_max(insets->left,corner_left);
		insets->top=gui_safe_area_max(insets->top,corner_top);
		insets->right=gui_safe_area_max(insets->right,corner_right);
		insets->bottom=gui_safe_area_max(insets->bottom,corner_bottom);
		break;
	case 90:
		insets->left=gui_safe_area_max(insets->left,corner_bottom);
		insets->top=gui_safe_area_max(insets->top,corner_left);
		insets->right=gui_safe_area_max(insets->right,corner_top);
		insets->bottom=gui_safe_area_max(insets->bottom,corner_right);
		break;
	case 180:
		insets->left=gui_safe_area_max(insets->left,corner_right);
		insets->top=gui_safe_area_max(insets->top,corner_bottom);
		insets->right=gui_safe_area_max(insets->right,corner_left);
		insets->bottom=gui_safe_area_max(insets->bottom,corner_top);
		break;
	case 270:
		insets->left=gui_safe_area_max(insets->left,corner_top);
		insets->top=gui_safe_area_max(insets->top,corner_right);
		insets->right=gui_safe_area_max(insets->right,corner_bottom);
		insets->bottom=gui_safe_area_max(insets->bottom,corner_left);
		break;
	}
}

static int gui_safe_area_circle_insets(
	const gui_safe_area*area,uint32_t rotation,uint32_t physical_width,
	uint32_t physical_height,uint32_t logical_width,uint32_t logical_height,
	gui_safe_insets*insets
){
	uint64_t half,radius;
	uint32_t cx,cy;
	if(area->clip.kind==GUI_CLIP_UNKNOWN)return 0;
	if(area->clip.kind==GUI_CLIP_RECT){
		uint32_t x=area->clip.x,y=area->clip.y,w=area->clip.width,h=area->clip.height;
		uint32_t oldw=w;
		if((uint64_t)x+w>physical_width||(uint64_t)y+h>physical_height)return ERANGE;
		cx=x,cy=y;
		switch(rotation){
		case 0:break;
		case 90:cx=physical_height-y-h,cy=x,w=h,h=oldw;break;
		case 180:cx=physical_width-x-w,cy=physical_height-y-h;break;
		case 270:cx=y,cy=physical_width-x-w,w=h,h=oldw;break;
		default:return EINVAL;
		}
		if((uint64_t)cx+w>logical_width||(uint64_t)cy+h>logical_height)return ERANGE;
		insets->left=gui_safe_area_max(insets->left,cx);
		insets->top=gui_safe_area_max(insets->top,cy);
		insets->right=gui_safe_area_max(insets->right,logical_width-cx-w);
		insets->bottom=gui_safe_area_max(insets->bottom,logical_height-cy-h);
		return 0;
	}
	if(area->clip.kind!=GUI_CLIP_CIRCLE)return EINVAL;
	radius=area->clip.radius;
	if(!radius||area->clip.cx>physical_width||area->clip.cy>physical_height||
		radius>area->clip.cx||radius>physical_width-area->clip.cx||
		radius>area->clip.cy||radius>physical_height-area->clip.cy)return ERANGE;
	half=gui_safe_area_circle_half((uint32_t)radius);
	switch(rotation){
	case 0:cx=area->clip.cx,cy=area->clip.cy;break;
	case 90:cx=physical_height-area->clip.cy,cy=area->clip.cx;break;
	case 180:cx=physical_width-area->clip.cx,cy=physical_height-area->clip.cy;break;
	case 270:cx=area->clip.cy,cy=physical_width-area->clip.cx;break;
	default:return EINVAL;
	}
	if(cx<half||cy<half||cx+half>logical_width||cy+half>logical_height)return ERANGE;
	insets->left=gui_safe_area_max(insets->left,cx-(uint32_t)half);
	insets->top=gui_safe_area_max(insets->top,cy-(uint32_t)half);
	insets->right=gui_safe_area_max(insets->right,logical_width-cx-(uint32_t)half);
	insets->bottom=gui_safe_area_max(insets->bottom,logical_height-cy-(uint32_t)half);
	return 0;
}

int gui_safe_area_insets(
	const gui_safe_area*area,uint32_t rotation,uint32_t width,uint32_t height,
	gui_safe_insets*insets
){
	uint32_t physical_width,physical_height;
	int r;
	if(!area||!insets||!width||!height||
		(rotation!=0&&rotation!=90&&rotation!=180&&rotation!=270)){
		errno=EINVAL;
		return -1;
	}
	memset(insets,0,sizeof(*insets));
	if(rotation==90||rotation==270)
		physical_width=height,physical_height=width;
	else physical_width=width,physical_height=height;
	for(size_t index=0;index<area->cutout_count;index++)
		if((r=gui_safe_area_rotate_cutout(
			&area->cutouts[index],rotation,physical_width,physical_height,
			width,height,insets
		))!=0){errno=r;return -1;}
	if((r=gui_safe_area_circle_insets(
		area,rotation,physical_width,physical_height,width,height,insets
	))!=0){errno=r;return -1;}
	gui_safe_area_rotate_corners(
		area,rotation,physical_width,physical_height,width,height,insets
	);
	if((uint64_t)insets->left+insets->right>=width||
		(uint64_t)insets->top+insets->bottom>=height){
		errno=ENOSPC;
		return -1;
	}
	return 0;
}

int gui_safe_area_content_rect(
	const gui_safe_area*area,uint32_t rotation,uint32_t width,uint32_t height,
	gui_rect*rect
){
	gui_safe_insets insets;
	if(!rect){errno=EINVAL;return -1;}
	if(gui_safe_area_insets(area,rotation,width,height,&insets)<0)return -1;
	*rect=(gui_rect){
		.x=(int32_t)insets.left,
		.y=(int32_t)insets.top,
		.width=width-insets.left-insets.right,
		.height=height-insets.top-insets.bottom,
	};
	return 0;
}
