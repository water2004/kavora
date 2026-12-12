/* SPDX-License-Identifier: MIT */
module fog_shadow_slices;

import "rtx/algorithm/air_medium.slang";
import "rtx/pass/air_parameters.slang";
#include "rtx/pass/volumetrics/air_shadow.h"

// Any unobstructed camera segment in the atmosphere is at most the sum of
// the distances to the lower sphere's horizon from its two endpoints. Bound
// the light-axis coordinate at its far end, including the full light disk.
public bool fogShadowLightInView(AirArgs air, AirLight light, float3 camera)
{
  const float3 p = airCoordinates(air, camera);
  const float axial = air.innerRadius * dot(air.up, light.directionToLight) + dot(p, light.directionToLight);
  if (axial >= 0) return true;
  const float observerHorizon2 = dot(p, p + 2.0f * air.innerRadius * air.up);
  if (observerHorizon2 < 0) return true;
  const float topHorizon = sqrt(air.atmosphereHeight * (2.0f * air.innerRadius + air.atmosphereHeight));
  const float disk = (air.innerRadius + air.atmosphereHeight) * max(sin(light.angularRadius), 1e-6f);
  return axial + sqrt(observerHorizon2) + 2.0f * topHorizon + disk >= 0;
}

// A ray starting at the camera projects to one radial line in a directional
// light's shadow plane. Ring coordinates are normalized by the near field radius.
public float fogShadowRadius(float ring)
{
  const float u = ring / FOG_SHADOW_RINGS;
  return u / (5.0f - 4.0f * u);
}

public float fogShadowRing(float radius)
{
  return (5.0f * FOG_SHADOW_RINGS) * radius / (1.0f + 4.0f * radius);
}

// Cell average of smoothstep over the outer radial octave. Factoring the
// divided difference keeps the result well defined even for vanishing spans.
// Use the same scalar for analytic visibility and every unresolved RGB term.
public float fogShadowFarWeight(float2 radii)
{
  const float2 t = saturate(2.0f * radii - 1.0f);
  return saturate(t.x * t.y + (1.0f - 0.5f * (t.x + t.y)) * dot(t, t));
}

// Heap index 1 is the root. Leaves start at FOG_SHADOW_RINGS.
public uint2 fogShadowNode(uint slice, uint node)
{
  return uint2(node, FOG_SHADOW_FIRST_ROW + 3 * slice);
}

public uint2 fogShadowTap(uint slice, uint ring, uint tap)
{
  return uint2(2 * ring + (tap & 1), FOG_SHADOW_FIRST_ROW + 3 * slice + 1 + (tap >> 1));
}
