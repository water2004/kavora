/* SPDX-License-Identifier: MIT */
#include "rtx/pass/common_bindings.slangh"
#include "rtx/pass/volumetrics/volume_nrc.h"
import "rtx/concept/volume/volume_nrc_grid.slang";
import "rtx/algorithm/volume_nrc_network.slang";

layout(binding = VOLUME_NRC_SKY_SAMPLES_BINDING)
Texture2D<float4> SkySamples;
layout(binding = VOLUME_NRC_FEATURES_BINDING)
RWStructuredBuffer<VolumeNrcFeature> Features;
layout(binding = VOLUME_NRC_PARAMETERS_BINDING)
RWStructuredBuffer<float4> Parameters;
layout(binding = VOLUME_NRC_GRADIENTS_BINDING)
StructuredBuffer<int> Gradients;
layout(binding = VOLUME_NRC_WEIGHTS_BINDING)
RWByteAddressBuffer Weights;
[[vk::push_constant]] ConstantBuffer<VolumeNrcUpdate> Update;

float updateParameter(uint row, uint column, float inverseSamples, float inferenceBlend)
{
  const uint index = row * (VOLUME_NRC_WIDTH + 1) + column;
  float4 state = Parameters[index];
  const float value = nrcParameterValue(state, row, column);
  // Limit the update after averaging so bright, rare paths keep their sample weight.
  const float gradient = clamp(asfloat(Gradients[index]) * inverseSamples, -4.0f, 4.0f);
  state.y = lerp(gradient, state.y, 0.9f);
  state.z = lerp(gradient * gradient, state.z, 0.99f);
  state.w = min(state.w + 1.0f, 1024.0f);
  const float mean = state.y / (1.0f - pow(0.9f, state.w));
  const float squareMean = state.z / (1.0f - pow(0.99f, state.w));
  state.x = value - 0.005f * mean / (sqrt(squareMean) + 1e-6f);
  Parameters[index] = state;

  // Train on the live Adam iterate. Publish its mean so a noisy minibatch
  // cannot brighten the entire fog field at once. The first update seeds it.
  const uint address = VOLUME_NRC_TENSOR_BYTES + 4 * index;
  const float previous = asfloat(Weights.Load(address));
  const float published = lerp(previous, state.x, max(inferenceBlend, rcp(state.w)));
  Weights.Store(address, asuint(published));
  return published;
}

void publishRows(uint pair)
{
  const float inverseSamples = rcp(float(max(1, Gradients[VOLUME_NRC_PARAMETER_COUNT])));
  const float retention = 1.0f - rcp(float(cb.volumeArgs.fogCacheMaxSamples));
  const float inferenceBlend = 1.0f - pow(retention, Update.elapsedReferenceFrames);
  // Only the published decoder converts back to physical units. Keep Adam
  // and the running mean in training units, including the decoder biases.
  const float scale = 2 * pair < VOLUME_NRC_WIDTH ? 1.0f : volumeNrcRadianceUnit(SkySamples);
  float2 biases = 0;
  [unroll]
  for (uint lane = 0; lane < 2; lane++)
  {
    const uint row = 2 * pair + lane;
    [unroll]
    for (uint column = 0; column < VOLUME_NRC_WIDTH; column += 2)
    {
      float2 value = 0;
      if (row < VOLUME_NRC_PARAMETER_ROWS)
      {
        value.x = updateParameter(row, column, inverseSamples, inferenceBlend);
        value.y = updateParameter(row, column + 1, inverseSamples, inferenceBlend);
      }
      Weights.Store(row * VOLUME_NRC_TENSOR_ROW_BYTES + 2 * column, packHalf2x16(value * scale));
    }
    if (row < VOLUME_NRC_PARAMETER_ROWS)
    {
      biases[lane] = updateParameter(row, VOLUME_NRC_WIDTH, inverseSamples, inferenceBlend);
    }
  }
  Weights.Store(VOLUME_NRC_BIAS_OFFSET + 4 * pair, packHalf2x16(biases * scale));
}

[shader("compute")]
[numthreads(8, 4, 2)]
void main(uint3 task : SV_DispatchThreadID)
{
  if (task.y == 0 && task.z == 0 && task.x < VOLUME_NRC_TENSOR_ROWS / 2)
  {
    publishRows(task.x);
  }

  const uint level = task.x / VOLUME_NRC_BRICKS_X;
  const int3 cell = int3(task.x % VOLUME_NRC_BRICKS_X, task.yz);
  const VolumeNrcGrid grid = VolumeNrcGrid(level, cb.volumeArgs.fogSceneOrigin, cb.volumeArgs.fogCacheCamera);
  const int3 key = grid.worldBase + cell;
  const uint index = grid.modelIndex(key);
  const uint base = VOLUME_NRC_GRADIENT_FEATURE_BASE + 3 * index;
  const float weight = float(Gradients[base + 2]) * 0x1.0p-16f;
  VolumeNrcFeature feature = Features[index];
  if (any(feature.key != key))
  {
    feature = {};
    feature.key = key;
  }
  if (weight > 0)
  {
    const float2 gradient = asfloat(int2(Gradients[base], Gradients[base + 1])) / max(weight, 1.0f);
    feature.value = clamp(feature.value - 0.02f * clamp(gradient, -4.0f, 4.0f), -8.0f, 8.0f);
    feature.count = 1;
  }
  Features[index] = feature;
}
