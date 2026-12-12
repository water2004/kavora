// SPDX-FileCopyrightText: Copyright (c) 2026 Kavora contributors.
// SPDX-License-Identifier: MIT
module optical_screen_lighting;

#include "rtx/utility/shader_types.h"
#include "rtx/utility/brdf.slangh"

// Secondary linear Z is idle under RR. Negative finite floats carry a compacted
// texel index and a geometrical weight. The low 25 bits cover an 8K image.
public float packOpticalDonor(uint index, float confidence)
{
  const uint weight = uint(round(32.0f * saturate(confidence)));
  if (index >= (1u << 25) || weight == 0)
  {
    return 0.0f;
  }
  return asfloat(0x80000000u | (weight << 25) | index);
}

public float unpackOpticalDonor(float value, uint width, out uint2 slot)
{
  const uint packed = asuint(value);
  const uint index = packed & ((1u << 25) - 1u);
  slot = uint2(index % width, index / width);
  // Two estimates of the same light integral get equal weight at perfect agreement.
  const uint weight = (packed >> 25) & 63u;
  return value < 0.0f && weight <= 32u ? float(weight) / 64.0f : 0.0f;
}

public float opticalDonorConfidence(float2 pixel, float2 extent, float3 delta, float3 geometricNormal,
  float normalAgreement, float radius)
{
  const float2 edge = min(pixel, extent - pixel);
  const float edgeWeight = smoothstep(0.0f, 3.0f, min(edge.x, edge.y));
  const float3 offset = delta / radius;
  const float distanceWeight = 1.0f - smoothstep(0.25f, 2.25f, dot(offset, offset));
  const float planeWeight = 1.0f - smoothstep(0.025f, 0.125f, abs(dot(offset, geometricNormal)));
  return edgeWeight * distanceWeight * planeWeight * smoothstep(0.99f, 0.999f, normalAgreement);
}

public float3 evaluateOpticalDiffuse(float3 incident, float3 lightDirection, float3 view, float3 normal,
  float3 albedo, float roughness)
{
  const float nv = dot(normal, view);
  if (dot(normal, lightDirection) <= 0.0f || nv <= 0.0f)
  {
    return float3(0.0f);
  }
  const float3 light = normalize(lightDirection);
  const float nl = dot(normal, light);
  const float nh = dot(normal, normalize(light + view));
  return incident * nl * evalHammonDiffuse(albedo, roughness, dot(light, view), nl, nv, nh);
}
