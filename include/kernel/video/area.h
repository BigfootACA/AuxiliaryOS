//
// Created by bigfoot on 2023/11/1.
//

#ifndef _VIDEO_AREA_H
#define _VIDEO_AREA_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct point point;
typedef struct area area;
#if defined(HAVE_uint64_t)
struct point{uint64_t x,y;};
struct area{point s,d;};
#define HAVE_point
#define HAVE_area
#endif
#if defined(header_func)&&defined(force_inline)
#if defined(HAVE_uint64_t)
header_func force_inline void num_swap(uint64_t*n1,uint64_t*n2){
	uint64_t n;
	n=*n1,*n2=*n1,*n1=n;
}
#endif
#if defined(HAVE_point)
header_func force_inline void point_swap(point*pa,point*pb){
	num_swap(&pa->x,&pb->x);
	num_swap(&pa->y,&pb->y);
}
header_func force_inline void point_copy(point*dest,point*src){
	dest->x=src->x,dest->y=src->y;
}
#endif
#if defined(HAVE_area)
header_func force_inline void area_fix(area*a){
	if(a->s.x>a->d.x)num_swap(&a->s.x,&a->d.x);
	if(a->s.y>a->d.y)num_swap(&a->s.y,&a->d.y);
}
#if defined(HAVE_size_t)
header_func force_inline size_t area_get_width(area*a){
	area_fix(a);
	return a->d.x-a->s.x+1;
}
header_func force_inline size_t area_get_height(area*a){
	area_fix(a);
	return a->d.y-a->s.y+1;
}
#endif
#if defined(HAVE_bool)
#if defined(HAVE_point)
header_func force_inline bool point_is_in_area(point*p,area*a){
	area_fix(a);
	if(p->x<a->s.x||p->x>=a->d.x)return false;
	if(p->y<a->s.y||p->y>=a->d.y)return false;
	return true;
}
#endif
header_func force_inline bool area_is_cover_area(area*a1,area*a2){
	area_fix(a1);
	area_fix(a2);
	return (a1->s.x<=a2->d.x)&&
		(a1->d.x>=a2->s.x)&&
		(a1->s.y<=a2->d.y)&&
		(a1->d.y>=a2->s.y);
}
#endif
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
