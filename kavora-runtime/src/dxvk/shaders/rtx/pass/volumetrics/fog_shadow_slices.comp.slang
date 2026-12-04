/* SPDX-License-Identifier: MIT */
#include "rtx/pass/common_bindings.slangh"
#include "rtx/concept/ray/ray.slangh"
#include "rtx/pass/volumetrics/directional_shadow_depth.slangh"
#include "rtx/algorithm/air_shadow_grid.slangh"
import "rtx/algorithm/fog_shadow_slices.slang";

layout(binding = AIR_SHADOW_BUILD_BINDING)
RWTexture2DArray<float2> ShadowDepth;
groupshared float2 bounds[2][FOG_SHADOW_RINGS];

[shader("compute")]
[numthreads(FOG_SHADOW_RINGS, 2, 1)]
void main(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
  const uint ring = lane.x;
  const uint side = lane.y;
  const uint slice = group.x;
  const uint light = group.z;
  const AirArgs air = cb.volumeArgs.air;
  if (!any(air.lights[light].irradiance > 0) ||
      !fogShadowLightInView(air, air.lights[light], cameraGetWorldPosition(cb.camera))) return;
  const AirShadowGrid grid = AirShadowGrid(air, light);
  const float angle = (slice + (side + 0.5f) * 0.5f) * (2.0f * 3.14159265359f / FOG_SHADOW_SLICES);
  float sine, cosine;
  sincos(angle, sine, cosine);
  const float3 radial = grid.scale * (grid.u * cosine + grid.v * sine);
  const float inner = fogShadowRadius(ring);
  const float outer = fogShadowRadius(ring + 1);
  float2 range = float2(floatMax, -floatMax);
  [unroll]
  for (uint halfIndex = 0; halfIndex < 2; ++halfIndex)
  {
    // Stratify in physical distance. Opposite sides of the sector use
    // complementary offsets and keep the same quadrature as the light moves.
    const float jitter = randomFloat(uint2(2 * ring + halfIndex, slice));
    const float radius = lerp(inner, outer, 0.5f * (halfIndex + (side == 0 ? jitter : 1.0f - jitter)));
    const float2 hit = atmosphericShadowDepth(air, radius * radial, grid.light);
    const float2 depths = float2(hit.x, max(hit.x, hit.y));
    ShadowDepth[uint3(fogShadowTap(slice, ring, 2 * side + halfIndex), light)] = depths;
    range = float2(min(range.x, depths.x), max(range.y, depths.y));
  }
  bounds[side][ring] = range;
  GroupMemoryBarrierWithGroupSync();
  if (side == 0)
  {
    const float2 other = bounds[1][ring];
    const float2 leaf = float2(min(range.x, other.x), max(range.y, other.y));
    bounds[0][ring] = leaf;
    ShadowDepth[uint3(fogShadowNode(slice, FOG_SHADOW_RINGS + ring), light)] = leaf;
  }
  [unroll]
  for (uint width = 2; width <= FOG_SHADOW_RINGS; width *= 2)
  {
    GroupMemoryBarrierWithGroupSync();
    if (side == 0 && ring % width == 0)
    {
      const float2 a = bounds[0][ring];
      const float2 b = bounds[0][ring + width / 2];
      const float2 parent = float2(min(a.x, b.x), max(a.y, b.y));
      bounds[0][ring] = parent;
      ShadowDepth[uint3(fogShadowNode(slice, (FOG_SHADOW_RINGS + ring) / width), light)] = parent;
    }
  }
}
