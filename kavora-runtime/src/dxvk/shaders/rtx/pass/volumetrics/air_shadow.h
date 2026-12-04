/* SPDX-License-Identifier: MIT */
#pragma once

#define AIR_SHADOW_RESOLUTION 256
#define AIR_SHADOW_PROJECTION_SCALE_KM 0.064f
#define AIR_SHADOW_TILE_SIZE 8
#define AIR_SHADOW_TILE_COUNT (AIR_SHADOW_RESOLUTION / AIR_SHADOW_TILE_SIZE)
// Store one depth bound per workgroup after the base projection. Both light
// layers keep a single image/view and are produced in the same dispatch.
#define AIR_SHADOW_BOUND_ROWS ((AIR_SHADOW_TILE_COUNT * AIR_SHADOW_TILE_COUNT + AIR_SHADOW_RESOLUTION - 1) / AIR_SHADOW_RESOLUTION)
#define FOG_SHADOW_RINGS (AIR_SHADOW_RESOLUTION / 2)
#define FOG_SHADOW_SLICES 256
#define FOG_SHADOW_FIRST_ROW (AIR_SHADOW_RESOLUTION + AIR_SHADOW_BOUND_ROWS)
// Each slice has one row of tree bounds and two rows of 2x2 depth samples.
#define FOG_SHADOW_ROWS (3 * FOG_SHADOW_SLICES)
#define AIR_SHADOW_BUILD_BINDING 40
