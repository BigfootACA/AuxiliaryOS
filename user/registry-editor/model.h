/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_REGISTRY_EDITOR_MODEL_H
#define AUXILIARYOS_USER_REGISTRY_EDITOR_MODEL_H

#include <gui/apphost-native.h>
#include <script/script.h>

const script_api *registry_editor_model_apis(size_t *count);
void registry_editor_model_bind(const struct aux_app_native_host *host);
void registry_editor_model_fini(void);

#endif
