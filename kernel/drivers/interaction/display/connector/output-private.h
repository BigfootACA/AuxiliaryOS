/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_CONNECTOR_OUTPUT_PRIVATE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_CONNECTOR_OUTPUT_PRIVATE_H

#include<kernel/interaction/display/display.h>

extern int display_pipeline_present(device*dev,gfx_bo*bo,const area*damage,display_frame_state*state,bool*retained);
extern int display_pipeline_present_check(device*dev,const gfx_bo*bo);
extern int display_pipeline_present_stop(device*dev);

extern int display_output_timing_check(const display_timing*mode);
extern int display_pipeline_reserve(display_pipeline*pipeline,size_t required);
extern int display_output_bridge_mode_valid(display_bridge*bridge,const display_timing*mode);
extern int display_output_enable_locked(display_output*output,size_t index);
extern int display_output_disable_locked(display_output *output);
extern int display_output_unregister_locked(display_output*output);
extern int display_output_begin_unregister_locked(display_output*output);
extern void display_output_cancel_unregister_locked(display_output*output);

#endif
