/* SPDX-License-Identifier: GPL-3.0-or-later
 * DIM Link — Optional 640x480 DTD1: Center-Cluster Multi-Gauge Plane
 */
#pragma once
#include <ihu/ihu.h>

#ifdef __cplusplus
extern "C" {
#endif

void dim_plane_init(const wchar_t *base_dir);
void dim_plane_stop(void);

#ifdef __cplusplus
}
#endif
