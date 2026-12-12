// SPDX-FileCopyrightText: Copyright (c) 2026 Kavora contributors
// SPDX-License-Identifier: MIT
import "rtx/algorithm/air_medium.slang";
import "rtx/algorithm/atmosphere.slang";
import "rtx/algorithm/fog_medium.slang";
import "rtx/pass/volume_parameters.slang";
#include "rtx/utility/shader_types.slangh"
#include "rtx/utility/packing.slangh"

struct LayeredFog : IAtmosphereFog
{
  static bool interval(VolumeArgs args, float3 origin, float3 direction, float distance, out float2 range)
  {
    range = float2(0, 30);
    return true;
  }

  static FogMedium sampleMedium(VolumeArgs args, float3 from, float3 to, float distance)
  {
    const float t = 0.5f * (from.x + to.x);
    if (t < 6.0f) return { float3(0.19f, 0.04f, 0.012f), float3(0.13f, 0.035f, 0.008f) };
    if (t < 16.0f) return { float3(0.021f, 0.11f, 0.048f), float3(0.018f, 0.06f, 0.035f) };
    return { float3(0.065f, 0.018f, 0.12f), float3(0.04f, 0.013f, 0.096f) };
  }

  static float3 transmittance(VolumeArgs args, float3 origin, float3 direction, float distance) { return 1; }
};

// A hard illumination boundary changes the source inside continuous fog.
float3 indirect(float3 t, float2 zone)
{
  const float3 lift = select((t >= zone.x) && (t < zone.y), float3(0.14f, 0.08f, 0.19f), float3(0));
  return float3(0.8f, 0.46f, 1.25f) + t * float3(0.013f, 0.025f, 0.009f) + lift;
}

struct TestRay
{
  float4 interval; // light entry, exit, receiver, quantile
  float4 clouds;   // two cloud transmissions at 6 and 16
};
StructuredBuffer<TestRay> Cases;
RWStructuredBuffer<float4> Results;
Texture2D<float4> AirTable;
SamplerState AirSampler;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint index : SV_DispatchThreadID)
{
  uint count, stride;
  Cases.GetDimensions(count, stride);
  if (index >= count) return;
  const TestRay test = Cases[index];
  VolumeArgs volume = {};
  volume.enable = 1;
  volume.fogLighting = kFogLightingRayTraced;
  volume.ambientRadiance = float3(0.2f, 0.4f, 0.7f);
  AtmosphereRay ray = {};
  ray.direction = float3(1, 0, 0);
  ray.fogInterval = float2(0, 30);
  const AirTables tables = { AirTable, AirTable, AirSampler, float3(0) };
  const ClearFogRadiance fog = {};
  var haze = IntegratedAtmosphereHaze<LayeredFog, ClearFogRadiance, UnobstructedAir, true, false, true>(
    fog, volume, ray, test.interval.z, tables);
  FogScatterEstimate estimate = FogScatterEstimate(test.interval.w);
  AtmosphereSegment transfer = emptyAtmosphereSegment();
  float2 guide = 0;
  float previous = 0;
  [unroll]
  for (uint i = 0; i < 3; ++i)
  {
    const float boundary = i == 0 ? 6.0f : (i == 1 ? 16.0f : test.interval.z);
    const float end = min(boundary, test.interval.z);
    if (end > previous)
    {
      const float cloud = i < 2 && end < test.interval.z ? test.clouds[i] : 1.0f;
      const AtmosphereSegment part = haze.range(volume, ray, previous, end, tables,
        transfer.transmittance, cloud, estimate, guide);
      transfer = composeAtmosphereSegments(transfer, part);
      transfer.transmittance *= cloud;
    }
    previous = end;
  }
  const FogScatterSample sample = estimate.sample();
  const float3 depths = estimate.localCentroid();
  const float2 zone = test.interval.xy;
  const uint packed = any(estimate.localMass > 0.0f) ? colorToRGB9E5(indirect(depths, zone)) : 0;
  const float3 proxy = rgb9e5ToColor(packed);
  const float3 control = estimate.localMass * proxy;
  const float3 direct = 0.08f + 0.03f * cos(0.11f * sample.distance + float3(0.0f, 0.7f, 1.6f));
  const float3 incident = direct + indirect(sample.distance.xxx, zone);
  const float3 radiance = transfer.radiance + control + sample.weight * (incident - proxy);
  const bool inZone = sample.distance >= zone.x && sample.distance < zone.y;
  Results[7 * index] = float4(estimate.localMass, sample.distance);
  Results[7 * index + 1] = float4(depths, float(inZone));
  Results[7 * index + 2] = float4(sample.weight, 0);
  Results[7 * index + 3] = float4(control - sample.weight * proxy, 0);
  Results[7 * index + 4] = float4(transfer.radiance, asfloat(packed));
  Results[7 * index + 5] = float4(transfer.transmittance, 0);
  Results[7 * index + 6] = float4(radiance, 0);
}
