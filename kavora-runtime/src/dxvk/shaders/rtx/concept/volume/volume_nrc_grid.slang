/* SPDX-License-Identifier: MIT */
module volume_nrc_grid;

#include "rtx/pass/volumetrics/volume_nrc.h"

public static const int3 volumeNrcBrickCount = int3(VOLUME_NRC_BRICKS_X, VOLUME_NRC_BRICKS_Y, VOLUME_NRC_BRICKS_Z);
public static const int3 volumeNrcProbeCount = volumeNrcBrickCount * VOLUME_NRC_SAMPLES_PER_AXIS;

public struct VolumeNrcGrid
{
  public uint level;
  public int3 worldBase;
  public float3 sceneBase;
  public float brickSize;

  public __init(uint level, int2 sceneOrigin, float3 camera)
  {
    this.level = level;
    // Use Euclidean division on the integer world origin. Fractional positions
    // remain small at the world border and changing scene origin preserves keys.
    const int size = 2 << (2 * level);
    const int3 origin = int3(sceneOrigin.x, 0, sceneOrigin.y);
    const int3 remainder = origin & (size - 1);
    const int3 delta = int3(floor((camera + remainder) / size + 0.5f)) - volumeNrcBrickCount / 2;
    worldBase = (origin - remainder) / size + delta;
    sceneBase = float3(delta * size - remainder);
    brickSize = float(size);
  }

  // The atlas moves by whole bricks, but the basis moves continuously.
  // Nearest-brick snapping costs at most half a brick. Leave the other half
  // for trilinear support. Only the per-height background reaches the faces.
  public float window(float3 camera, float3 point)
  {
    const float3 halfSize = 0.5f * float3(volumeNrcBrickCount);
    const float3 margin = halfSize - 1.0f - abs(point - camera) / brickSize;
    const float3 t = saturate(margin / (0.25f * halfSize));
    const float3 w = t * t * (3.0f - 2.0f * t);
    return w.x * w.y * w.z;
  }

  // Coarse codes are trained without a taper. Their spatial residual is
  // windowed exactly once when the inference texture is published.
  public float featureWeight(float3 camera, float3 point)
  {
    return level + 1 == VOLUME_NRC_LEVELS ? 1.0f : window(camera, point);
  }

  public uint modelIndex(int3 worldBrick)
  {
    const int3 slot = worldBrick & (volumeNrcBrickCount - 1);
    return uint(((int(level) * volumeNrcBrickCount.z + slot.z) * volumeNrcBrickCount.y + slot.y)
      * volumeNrcBrickCount.x + slot.x);
  }

  public float3 position(int3 brick, float3 offset)
  {
    return sceneBase + (float3(brick) + offset) * brickSize;
  }

  public float3 probeCoordinates(float3 position)
  {
    return (position - sceneBase) * (VOLUME_NRC_SAMPLES_PER_AXIS / brickSize);
  }

  public float3 textureCoordinates(float3 probes)
  {
    const float3 texel = clamp(probes, 0.5f, float3(volumeNrcProbeCount) - 0.5f)
      + float3(level * volumeNrcProbeCount.x, 0, 0);
    return texel / float3(volumeNrcProbeCount * int3(VOLUME_NRC_LEVELS, 1, 1));
  }
}
