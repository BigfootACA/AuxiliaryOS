/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_BRIDGE_CHAIN_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_BRIDGE_CHAIN_H

#include<kernel/interaction/display/display.h>

extern int display_bridge_chain_count(display_bridge*bridge,size_t*count);
extern display_bridge*display_bridge_chain_at(display_bridge*bridge,size_t index);

#endif
