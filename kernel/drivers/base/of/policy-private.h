/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _OF_POLICY_PRIVATE_H
#define _OF_POLICY_PRIVATE_H
#include<kernel/core/of-tree.h>

extern int of_tree_policy(uint64_t ram,const char*option,of_backend*backend);
extern int of_tree_fallback(of_backend backend,of_backend*next);
#endif
