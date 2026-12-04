/* SPDX-License-Identifier: MIT */
#include "rtx/pass/common_bindings.slangh"
#include "rtx/concept/ray/ray.slangh"
#include "rtx/pass/volumetrics/directional_shadow_depth.slangh"
#include "rtx/algorithm/air_shadow_grid.slangh"

layout(binding = AIR_SHADOW_BUILD_BINDING)
RWTexture2DArray<float2> ShadowDepth;

groupshared uint tileMaximum;

[shader("compute")]
[numthreads(AIR_SHADOW_TILE_SIZE, AIR_SHADOW_TILE_SIZE, 1)]
void main(uint3 cell : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
  if (index == 0) tileMaximum = 0;
  GroupMemoryBarrierWithGroupSync();
  const AirArgs air = cb.volumeArgs.air;
  // Border taps leave the finite projection. Such fog can query the actual scene.
  float2 depth = float2(-floatMax, floatMax);
  if (any(air.lights[cell.z].irradiance > 0) && all(cell.xy > 0) && all(cell.xy < AIR_SHADOW_RESOLUTION - 1))
  {
    const AirShadowGrid grid = AirShadowGrid(air, cell.z);
    depth = atmosphericShadowDepth(air, grid.offset(cell.xy), grid.light);
  }
  ShadowDepth[cell] = depth;
  const float highest = WaveActiveMax(max(depth.x, depth.y));
  if (WaveIsFirstLane())
  {
    // Flip the IEEE sign ordering for an unsigned atomic maximum (depths are signed).
    const uint bits = asuint(highest);
    InterlockedMax(tileMaximum, bits ^ ((bits & 0x80000000u) != 0 ? 0xffffffffu : 0x80000000u));
  }
  GroupMemoryBarrierWithGroupSync();
  if (index == 0)
  {
    const uint bits = tileMaximum ^ ((tileMaximum & 0x80000000u) != 0 ? 0x80000000u : 0xffffffffu);
    const uint2 address = AirShadowGrid.tileAddress(cell.xy / AIR_SHADOW_TILE_SIZE);
    ShadowDepth[uint3(address, cell.z)] = asfloat(bits);
  }
}
