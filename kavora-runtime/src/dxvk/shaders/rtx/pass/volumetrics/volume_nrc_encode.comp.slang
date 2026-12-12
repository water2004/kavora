/* SPDX-License-Identifier: MIT */
#include "rtx/pass/common_bindings.slangh"
#include "rtx/pass/volumetrics/volume_nrc.h"
import "rtx/concept/volume/volume_nrc_grid.slang";
import "rtx/algorithm/volume_nrc_network.slang";

layout(binding = VOLUME_NRC_FEATURES_BINDING)
StructuredBuffer<VolumeNrcFeature> Features;
layout(rg16f, binding = VOLUME_NRC_ENCODING_BINDING)
RWTexture3D<float2> Encoding;

// Keep the background in the same distribution as training. A vector of
// zeroes can be very far from the learned codes when illumination changes.
// One group owns a horizontal layer. No additional atlas or dispatch.
static const uint kLayerSize = VOLUME_NRC_BRICKS_X * VOLUME_NRC_BRICKS_Z;
groupshared float3 sums[kLayerSize];

[shader("compute")]
[numthreads(VOLUME_NRC_BRICKS_X, 1, VOLUME_NRC_BRICKS_Z)]
void main(uint3 task : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
  const uint level = task.x / VOLUME_NRC_BRICKS_X;
  const int3 cell = int3(task.x % VOLUME_NRC_BRICKS_X, task.yz);
  const VolumeArgs args = cb.volumeArgs;
  const VolumeNrcGrid grid = VolumeNrcGrid(level, args.fogSceneOrigin, args.fogCacheCamera);
  const int3 key = grid.worldBase + cell;
  const VolumeNrcFeature feature = Features[grid.modelIndex(key)];
  const bool valid = feature.count != 0 && all(feature.key == key);
  float2 value = valid ? feature.value : float2(0);
  if (level + 1 == VOLUME_NRC_LEVELS)
  {
    sums[lane] = float3(value, float(valid));
    [unroll]
    for (uint stride = kLayerSize / 2; stride > 0; stride /= 2)
    {
      GroupMemoryBarrierWithGroupSync();
      if (lane < stride) sums[lane] += sums[lane + stride];
    }
    GroupMemoryBarrierWithGroupSync();
    const float2 background = sums[0].xy / max(sums[0].z, 1.0f);
    const float weight = valid ? grid.window(args.fogCacheCamera, grid.position(cell, 0.5f)) : 0.0f;
    value = lerp(background, value, weight);
  }
  Encoding[task] = value;
}
