/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"axis-navigation.h"
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdbool.h>

#define DESKTOP_SHELL_AXIS_HI_RES_UNITS 120

static int64_t desktop_shell_axis_add(int64_t value,int64_t increment){
	if(increment>0&&value>INT64_MAX-increment)return INT64_MAX;
	if(increment<0&&value<INT64_MIN-increment)return INT64_MIN;
	return value+increment;
}

static int desktop_shell_axis_int(int64_t value){
	if(value>INT_MAX)return INT_MAX;
	if(value<INT_MIN)return INT_MIN;
	return (int)value;
}

int desktop_shell_axis_steps(
	int64_t*vertical_remainder,int64_t*horizontal_remainder,
	uint16_t code,int64_t value
){
	int64_t*remainder,total,steps;
	bool high_resolution,vertical;
	if(!value)return 0;
	switch(code){
	case REL_WHEEL:vertical=true,high_resolution=false,remainder=vertical_remainder;break;
	case REL_WHEEL_HI_RES:vertical=true,high_resolution=true,remainder=vertical_remainder;break;
	case REL_HWHEEL:vertical=false,high_resolution=false,remainder=horizontal_remainder;break;
	case REL_HWHEEL_HI_RES:vertical=false,high_resolution=true,remainder=horizontal_remainder;break;
	default:return 0;
	}
	if(!remainder)return 0;
	if(high_resolution){
		total=desktop_shell_axis_add(*remainder,value);
		steps=total/DESKTOP_SHELL_AXIS_HI_RES_UNITS;
		*remainder=total%DESKTOP_SHELL_AXIS_HI_RES_UNITS;
	}else *remainder=0,steps=value;
	if(vertical)steps=-steps;
	return desktop_shell_axis_int(steps);
}

static uint64_t desktop_shell_axis_magnitude(int steps){
	return steps<0?(uint64_t)(-(int64_t)steps):(uint64_t)steps;
}

size_t desktop_shell_axis_page(size_t current,size_t count,int steps){
	uint64_t magnitude;
	size_t distance;
	if(!count)return 0;
	if(current>=count)current=count-1U;
	if(!steps)return current;
	magnitude=desktop_shell_axis_magnitude(steps);
	if(steps<0){
		distance=magnitude>current?current:(size_t)magnitude;
		return current-distance;
	}
	distance=magnitude>count-1U-current?count-1U-current:(size_t)magnitude;
	return current+distance;
}

size_t desktop_shell_axis_wrap(size_t current,size_t count,int steps){
	size_t distance;
	if(!count)return 0;
	current%=count;
	if(!steps)return current;
	distance=(size_t)(desktop_shell_axis_magnitude(steps)%count);
	if(steps<0)return current>=distance?current-distance:count-(distance-current);
	return distance>=count-current?distance-(count-current):current+distance;
}
