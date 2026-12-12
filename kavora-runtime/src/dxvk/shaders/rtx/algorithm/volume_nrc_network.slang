/* SPDX-License-Identifier: MIT */
module volume_nrc_network;

import "rtx/concept/volume/volume_nrc_grid.slang";
import "rtx/pass/volume_parameters.slang";
import "rtx/algorithm/fog_radiance_cache.slang";
#include "rtx/pass/volumetrics/volume_nrc.h"
#include "rtx/pass/volumetrics/volume_sky_sampling.h"
#include "rtx/utility/shader_types.slangh"

static const float kNrcLossFloor = 0.01f;

// Measure the frame in units of its incident sky DC. All four moments and
// all colours use the same unit. The floor of the relative loss also bounds
// the reciprocal for a black sky or a scene lit only by local emitters.
public float volumeNrcRadianceUnit(Texture2D<float4> sky)
{
  const float3 dc = float3(sky[uint2(0, VOLUME_SKY_MOMENTS_ROW)].w,
    sky[uint2(1, VOLUME_SKY_MOMENTS_ROW)].w, sky[uint2(2, VOLUME_SKY_MOMENTS_ROW)].w);
  const float luminance = dot(dc, float3(0.25f, 0.5f, 0.25f));
  return sqrt(kNrcLossFloor + luminance * luminance);
}

public struct VolumeNrcFeature
{
  public int3 key;
  public uint count;
  public float2 value;
};

// Keep the layer coordinates separate from the spatial codes. A rational
// height coordinate has no seam at +/- one scale height.
float2 volumeHeightCoordinates(VolumeArgs args, float3 position)
{
  const float h = dot(position, args.sceneUpDirection);
  const float2 delta = h - float2(args.heightFogBaseHeight, args.groundMistBaseHeight);
  const float upper = delta.x >= 0.0f ? args.heightFogFalloff : uint16BitsToF32(args.heightFogLowerFalloff);
  const float2 scale = float2(upper > 0.0f ? upper : 32.0f, max(args.groundMistFalloff, 1.0f));
  const float2 height = delta / (abs(delta) + scale);
  return float2(height.x, args.groundMistExtinction > 0.0f ? height.y : 0.0f);
}

public struct VolumeNrcEncoding
{
  uint indices[VOLUME_NRC_LEVELS * 8];
  float weights[VOLUME_NRC_LEVELS * 8];
  public float values[VOLUME_NRC_WIDTH];

  public __init(VolumeArgs args, StructuredBuffer<VolumeNrcFeature> features, float3 position)
  {
    [unroll]
    for (uint level = 0; level < VOLUME_NRC_LEVELS; level++)
    {
      const VolumeNrcGrid grid = VolumeNrcGrid(level, args.fogSceneOrigin, args.fogCacheCamera);
      const float3 cell = (position - grid.sceneBase) / grid.brickSize;
      const float fade = grid.featureWeight(args.fogCacheCamera, position);
      const float3 centre = clamp(cell - 0.5f, 0.0f, float3(volumeNrcBrickCount) - 1.0f);
      const int3 low = int3(floor(centre));
      const float3 t = frac(centre);
      float2 latent = 0;
      [unroll]
      for (uint corner = 0; corner < 8; corner++)
      {
        const int3 high = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
        const int3 key = grid.worldBase + min(low + high, volumeNrcBrickCount - 1);
        const uint index = grid.modelIndex(key);
        const float3 w = select(high != 0, t, 1.0f - t);
        const float weight = fade * w.x * w.y * w.z;
        const VolumeNrcFeature value = features[index];
        const uint cornerIndex = 8 * level + corner;
        indices[cornerIndex] = index;
        weights[cornerIndex] = weight;
        if (value.count && all(value.key == key))
        {
          latent += weight * value.value;
        }
      }
      values[2 * level] = latent.x;
      values[2 * level + 1] = latent.y;
    }
    const float2 height = volumeHeightCoordinates(args, position);
    values[6] = height.x;
    values[7] = height.y;
  }

  public void backward(float partials[VOLUME_NRC_WIDTH], RWStructuredBuffer<int> gradients)
  {
    [unroll]
    for (uint level = 0; level < VOLUME_NRC_LEVELS; level++)
    {
      [unroll]
      for (uint corner = 0; corner < 8; corner++)
      {
        const uint index = 8 * level + corner;
        const float weight = weights[index];
        if (weight > 0)
        {
          const uint base = VOLUME_NRC_GRADIENT_FEATURE_BASE + 3 * indices[index];
          nrcAddGradient(gradients, base, weight * partials[2 * level]);
          nrcAddGradient(gradients, base + 1, weight * partials[2 * level + 1]);
          InterlockedAdd(gradients[base + 2], int(round(weight * 65536.0f)));
        }
      }
    }
  }
};

public CoopVec<half, VOLUME_NRC_WIDTH> encodeVolumeQuery(VolumeArgs args,
  Sampler3D<float2> encoding, float3 position)
{
  CoopVec<half, VOLUME_NRC_WIDTH> x = CoopVec<half, VOLUME_NRC_WIDTH>(0);
  [unroll]
  for (uint level = 0; level < VOLUME_NRC_LEVELS; level++)
  {
    const VolumeNrcGrid grid = VolumeNrcGrid(level, args.fogSceneOrigin, args.fogCacheCamera);
    const float3 cell = (position - grid.sceneBase) / grid.brickSize;
    const float fade = grid.featureWeight(args.fogCacheCamera, position);
    const float3 centre = clamp(cell, 0.5f, float3(volumeNrcBrickCount) - 0.5f);
    const float3 uvw = (centre + float3(level * VOLUME_NRC_BRICKS_X, 0, 0))
      / float3(VOLUME_NRC_BRICKS_X * VOLUME_NRC_LEVELS, VOLUME_NRC_BRICKS_Y, VOLUME_NRC_BRICKS_Z);
    const float2 value = fade * encoding.SampleLevel(uvw, 0);
    x[2 * level] = half(value.x);
    x[2 * level + 1] = half(value.y);
  }
  const float2 height = volumeHeightCoordinates(args, position);
  x[6] = half(height.x);
  x[7] = half(height.y);
  return x;
}

void nrcAddGradient(RWStructuredBuffer<int> gradients, uint index, float value)
{
  if (value == 0.0f || !isfinite(value))
  {
    return;
  }
  // Use core 32-bit atomics for signed HDR sums on every supported device.
  int previous = 0;
  [loop]
  for (;;)
  {
    int observed;
    InterlockedCompareExchange(gradients[index], previous, asint(asfloat(previous) + value), observed);
    if (observed == previous)
    {
      return;
    }
    previous = observed;
  }
}

public float nrcParameterValue(float4 state, uint row, uint column)
{
  const uint index = row * (VOLUME_NRC_WIDTH + 1) + column;
  if (state.w > 0)
  {
    return state.x;
  }
  if (column == VOLUME_NRC_WIDTH)
  {
    return 0;
  }
  // Seed both layers so shared weights and spatial features receive a gradient
  // on the first update even when the feature cache starts empty.
  uint hash = (index + 1) * 747796405u + 2891336453u;
  hash = ((hash >> ((hash >> 28) + 4)) ^ hash) * 277803737u;
  return (float((hash >> 16) & 65535) / 65535.0f - 0.5f) * 0.4f;
}

float nrcParameter(StructuredBuffer<float4> parameters, uint row, uint column)
{
  return nrcParameterValue(parameters[row * (VOLUME_NRC_WIDTH + 1) + column], row, column);
}

float nrcActivate(float value)
{
  return max(value, 0.125f * value);
}

void nrcAccumulateGradient(RWStructuredBuffer<int> gradients, uint row, uint column, float value)
{
  const float partial = WaveActiveSum(value);
  if (WaveIsFirstLane())
  {
    nrcAddGradient(gradients, row * (VOLUME_NRC_WIDTH + 1) + column, partial);
  }
}

public void trainVolumeRadiance(VolumeNrcEncoding encoding, StructuredBuffer<float4> parameters,
  VolumeRadiance target, RWStructuredBuffer<int> gradients)
{
  float hidden[VOLUME_NRC_WIDTH];
  float activated[VOLUME_NRC_WIDTH];
  float prediction[VOLUME_NRC_OUTPUTS];
  [unroll]
  for (uint h = 0; h < VOLUME_NRC_WIDTH; h++)
  {
    float value = nrcParameter(parameters, h, VOLUME_NRC_WIDTH);
    [unroll]
    for (uint i = 0; i < VOLUME_NRC_WIDTH; i++)
    {
      value = mad(nrcParameter(parameters, h, i), encoding.values[i], value);
    }
    hidden[h] = value;
    activated[h] = nrcActivate(value);
  }
  [unroll]
  for (uint c = 0; c < VOLUME_NRC_OUTPUTS; c++)
  {
    const uint row = VOLUME_NRC_WIDTH + c;
    float value = nrcParameter(parameters, row, VOLUME_NRC_WIDTH);
    [unroll]
    for (uint h = 0; h < VOLUME_NRC_WIDTH; h++)
    {
      value = mad(nrcParameter(parameters, row, h), activated[h], value);
    }
    prediction[c] = value;
  }

  // All channels share the detached DC luminance in the relative L2 loss.
  const float dc = dot(float3(prediction[3], prediction[7], prediction[11]), float3(0.25f, 0.5f, 0.25f));
  const float normalizer = rcp(kNrcLossFloor + dc * dc);
  float hiddenPartials[VOLUME_NRC_WIDTH] = {};
  [unroll]
  for (uint c = 0; c < VOLUME_NRC_OUTPUTS; c++)
  {
    const uint row = VOLUME_NRC_WIDTH + c;
    const float error = (prediction[c] - target.moments[c / 4][c % 4]) * normalizer;
    nrcAccumulateGradient(gradients, row, VOLUME_NRC_WIDTH, error);
    [unroll]
    for (uint h = 0; h < VOLUME_NRC_WIDTH; h++)
    {
      hiddenPartials[h] += error * nrcParameter(parameters, row, h);
      nrcAccumulateGradient(gradients, row, h, error * activated[h]);
    }
  }
  float encodingPartials[VOLUME_NRC_WIDTH] = {};
  [unroll]
  for (uint h = 0; h < VOLUME_NRC_WIDTH; h++)
  {
    const float error = hiddenPartials[h] * (hidden[h] < 0 ? 0.125f : 1.0f);
    nrcAccumulateGradient(gradients, h, VOLUME_NRC_WIDTH, error);
    [unroll]
    for (uint i = 0; i < VOLUME_NRC_WIDTH; i++)
    {
      encodingPartials[i] += error * nrcParameter(parameters, h, i);
      nrcAccumulateGradient(gradients, h, i, error * encoding.values[i]);
    }
  }
  const uint activeCount = WaveActiveCountBits(true);
  if (WaveIsFirstLane())
  {
    InterlockedAdd(gradients[VOLUME_NRC_PARAMETER_COUNT], int(activeCount));
  }
  encoding.backward(encodingPartials, gradients);
}

public VolumeRadiance predictVolumeRadiance(ByteAddressBuffer weights, CoopVec<half, VOLUME_NRC_WIDTH> x)
{
  const int biases = VOLUME_NRC_BIAS_OFFSET;
  x = coopVecMatMulAdd<half, VOLUME_NRC_WIDTH, VOLUME_NRC_WIDTH, half>(x,
    CoopVecComponentType::Float16, weights, 0, CoopVecComponentType::Float16,
    weights, biases, CoopVecComponentType::Float16,
    CoopVecMatrixLayout::RowMajor, false, VOLUME_NRC_TENSOR_ROW_BYTES);
  x = max(x, half(0.125f) * x);
  const CoopVec<half, VOLUME_NRC_TENSOR_OUTPUTS> signal = coopVecMatMulAdd<half, VOLUME_NRC_TENSOR_OUTPUTS, VOLUME_NRC_WIDTH, half>(x,
    CoopVecComponentType::Float16, weights, VOLUME_NRC_DECODER_OFFSET, CoopVecComponentType::Float16,
    weights, biases + VOLUME_NRC_TENSOR_ROW_BYTES, CoopVecComponentType::Float16,
    CoopVecMatrixLayout::RowMajor, false, VOLUME_NRC_TENSOR_ROW_BYTES);
  VolumeRadiance result;
  [unroll]
  for (uint c = 0; c < 3; c++)
  {
    const uint offset = 4 * c;
    result.moments[c] = float4(signal[offset], signal[offset + 1], signal[offset + 2], signal[offset + 3]);
  }
  return result;
}
