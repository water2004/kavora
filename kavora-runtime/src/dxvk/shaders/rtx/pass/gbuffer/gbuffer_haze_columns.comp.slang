/* SPDX-License-Identifier: MIT */
#define RAY_TRACING_PRIMARY_RAY 1
#define GBUFFER_FEATURE_DEBUG_VIEW 0
import "rtx/concept/surface_material/translucent_medium.slang";

#include "rtx/pass/common_binding_indices.h"
#include "rtx/pass/common_bindings.slangh"
#include "rtx/concept/ray/ray.slangh"
#include "rtx/algorithm/scene_air.slangh"
#include "rtx/algorithm/scene_air_shadow.slangh"
#include "rtx/pass/gbuffer/camera_fog_beam.slangh"
#include "rtx/pass/gbuffer/gbuffer_binding_indices.h"
#include "rtx/utility/brdf.slangh"
#include "rtx/utility/noise.slangh"
#include "rtx/algorithm/volume_lighting.slangh"

layout(binding = GBUFFER_BINDING_LINEAR_WRAP_SAMPLER)
SamplerState LinearWrapSampler;
layout(binding = GBUFFER_BINDING_VOLUME_FILTERED_RADIANCE_INPUT)
Sampler3D<float4> VolumeFilteredRadiance;

#include "rtx/pass/gbuffer/primary_haze_cache.slangh"
#include "rtx/algorithm/material_medium.slangh"
import "rtx/algorithm/volume_optical_sampling.slang";

struct HazeReceivers
{
  float nearest;
  float farthest;
  float2 proposal;

  bool seesSky() { return proposal.y > 0.0f; }
  float proposalAt(float begin)
  {
    return begin < nearest ? 1.0f : (begin < farthest ? proposal.x : proposal.y);
  }
};

HazeReceivers hazeSceneDepths(uint2 begin, uint2 end)
{
  HazeReceivers receivers = {};
  receivers.nearest = floatMax;
  float firstDepth = 0.0f;
  float sumOffsets = 0.0f;
  uint finiteCount = 0;
  for (uint y = begin.y; y <= end.y; ++y)
  {
    for (uint x = begin.x; x <= end.x; ++x)
    {
      const float depth = loadAtmosphereEndpoint(uint2(x, y));
      if (depth < floatMax)
      {
        if (finiteCount == 0) firstDepth = depth;
        ++finiteCount;
        sumOffsets += depth - firstDepth;
        receivers.nearest = min(receivers.nearest, depth);
        receivers.farthest = max(receivers.farthest, depth);
      }
    }
  }
  const uint count = (end.x - begin.x + 1) * (end.y - begin.y + 1);
  const float skyCount = float(count - finiteCount);
  const float span = receivers.farthest - receivers.nearest;
  // Between the finite endpoints, the integral of the number of receivers still
  // visible is the sum of their remaining distances. Beyond them, only sky contributes.
  const float finiteReach = span > 0.0f
    ? clamp((sumOffsets + float(finiteCount) * (firstDepth - receivers.nearest)) / span, 1.0f, float(finiteCount))
    : 0.0f;
  receivers.proposal = sqrt((float2(finiteReach, 0.0f) + skyCount) / float(count));
  return receivers;
}

// Subdivide the fog between finite receiver depths in the logarithmic
// distance coordinate of FogTransportGrid. A sky-only column has no span.
float3 interiorFogDepths(HazeReceivers receivers, float2 fog, float worldToKilometers)
{
  const float begin = max(receivers.nearest, fog.x);
  const float end = min(receivers.farthest, fog.y);
  if (end <= begin) return 0;
  const float spacing = fogGridSpacing(worldToKilometers);
  const float a = begin - fog.x + spacing;
  const float b = end - fog.x + spacing;
  if (b <= 2.0f * a) return 0;
  // Grow new knots from existing ones to avoid a jump at each threshold.
  const float ratio = b / a;
  const float middle = sqrt(a * b);
  const float center = lerp(begin, fog.x + (middle - spacing), saturate(ratio - 2.0f));
  float3 splits = float3(center, 0.0f, 0.0f);
  if (ratio > 4.0f)
  {
    const float2 quarters = fog.x + (sqrt(middle * float2(a, b)) - spacing);
    splits.yz = lerp(center.xx, quarters, saturate(ratio - 4.0f));
  }
  return splits;
}

void sortHazeDepths(inout float depths[GBUFFER_HAZE_COLUMN_ENDPOINTS], float end, float3 splits)
{
  // Only reuse the implicit identity and duplicate terminal slots. Keep all
  // original interior anchors, including both changes of sampling proposal.
  [unroll]
  for (uint i = 0; i < GBUFFER_HAZE_COLUMN_ENDPOINTS - 1; ++i)
  {
    if (depths[i] <= 0.0f || depths[i] >= end)
    {
      depths[i] = splits.x;
      splits = float3(splits.yz, 0.0f);
    }
  }
  [unroll]
  for (uint i = 0; i < GBUFFER_HAZE_COLUMN_ENDPOINTS - 1; ++i)
  {
    [unroll]
    for (uint j = i + 1; j < GBUFFER_HAZE_COLUMN_ENDPOINTS - 1; ++j)
    {
      const float near = min(depths[i], depths[j]);
      depths[j] = max(depths[i], depths[j]);
      depths[i] = near;
    }
  }
}

void integrateHazeColumn(uint2 column, AtmosphereRay ray, HazeReceivers receivers, VolumeArgs volume)
{
  const float2 air = ray.airInterval;
  const float2 fog = ray.fogInterval;
  const float mediaEnd = max(air.y, fog.y);
  const float end = receivers.seesSky() ? mediaEnd : min(mediaEnd, receivers.farthest);
  const AirTables airTables = sceneAirTables(volume.air, LinearWrapSampler);
  const float finiteNear = receivers.nearest == floatMax ? 0.0f : min(receivers.nearest, end);
  const float finiteFar = receivers.nearest == floatMax ? end : min(receivers.farthest, end);
  // Keep scene depths, the fog boundaries and depth samples through the air.
  // The uppermost anchor covers the end of all radiance-producing media.
  float depths[GBUFFER_HAZE_COLUMN_ENDPOINTS] = { finiteNear, finiteFar, fog.x, fog.y,
    lerp(air.x, air.y, 0.03125f), lerp(air.x, air.y, 0.125f), lerp(air.x, air.y, 0.5f), end };
  sortHazeDepths(depths, end, interiorFogDepths(receivers, fog, volume.air.worldToKilometers));
  var haze = IntegratedAtmosphereHaze<SceneAtmosphereFog, NeuralFogRadiance, SceneAirVisibility, true, true, false, CameraFogBeam>(
    NeuralFogRadiance(VolumeFilteredRadiance), volume, ray, end, airTables);
  const uint base = hazeColumnOffset(column);
  FogScatterEstimate estimate = FogScatterEstimate(ray.lightingSampleOffset);
  AtmosphereSegment prefix = emptyAtmosphereSegment();
  float2 fogGuide = 0;
  float previous = 0;
  for (uint i = 0; i < GBUFFER_HAZE_COLUMN_ENDPOINTS; ++i)
  {
    const float next = depths[i];
    if (next > previous)
    {
      const AtmosphereSegment interval = haze.collect<true>(volume, ray, previous, next, airTables,
        prefix.transmittance, estimate, fogGuide, receivers.proposalAt(previous));
      prefix = composeAtmosphereSegments(prefix, interval);
    }
    const uint offset = base + GBUFFER_HAZE_QUERY_WORDS + i * GBUFFER_HAZE_COLUMN_ENDPOINT_WORDS;
    PathStorage[offset] = asuint(next);
    if (next > 0.0f || i == GBUFFER_HAZE_COLUMN_ENDPOINTS - 1)
    {
      storeHazeRadiance(offset, prefix.radiance);
      storeHazeTransmission(offset, prefix.transmittance);
    }
    if (next > 0.0f)
    {
      storeHazeFogGuide(offset, fogGuide);
    }
    previous = next;
  }
  storeHazeLightQuery(base, estimate.sample(), estimate.lightIndex);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 column : SV_DispatchThreadID)
{
  const uint stride = hazeColumnStride();
  if (any(column >= columnExtent(stride)))
  {
    return;
  }

  const uint2 begin = column * stride;
  const uint2 end = min(begin + stride - 1, cb.camera.resolution - 1);
  const Ray cameraRay = hazeColumnCameraRay(column, stride);
  // A column is used by bilinear reconstruction beyond its own tile. Include
  // every pixel with a nonzero weight before shortening the integral.
  const uint padding = stride / 2;
  const uint2 supportBegin = uint2(max(int2(begin) - int(padding), 0));
  const uint2 supportEnd = min(end + padding, cb.camera.resolution - 1);
  const HazeReceivers receivers = hazeSceneDepths(supportBegin, supportEnd);
  const float sceneEnd = receivers.seesSky() ? floatMax : receivers.farthest;
  const float u = volumeLightingSampleOffset(column, cb.frameIdx);
  const uint medium = cb.startInMediumMaterialIndex;
  if (medium != SURFACE_INDEX_INVALID)
  {
    const OpticalSample sample = sampleWaterScattering(materialMediumExtinction(medium),
      cb.volumeArgs.waterScattering, sceneEnd, u);
    storeHazeScatterQuery(hazeColumnOffset(column, true), { sample.weight, sample.distance });
    return;
  }

  VolumeArgs volume = cb.volumeArgs;
  volume.clouds.enable = 0;
  const AtmosphereRay ray = createAtmosphereRay<SceneAtmosphereFog>(volume, cameraRay.origin,
    cameraRay.direction, sceneEnd, 0, 0, u);
  integrateHazeColumn(column, ray, receivers, volume);
}
