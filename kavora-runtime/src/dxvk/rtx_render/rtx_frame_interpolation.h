/*
 * Copyright (c) 2026, NVIDIA CORPORATION. All rights reserved.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "rtx_camera.h"

namespace dxvk {
  // Immutable camera data consumed by NGX, without the renderer's matrix caches.
  struct RtxFrameGenerationCamera {
    Matrix4 viewToProjection;
    Matrix4 projectionToView;
    Matrix4 clipToPreviousClip;
    Matrix4 previousClipToClip;
    Vector2 jitter;
    Vector3 position;
    Vector3 up;
    Vector3 right;
    Vector3 direction;

    RtxFrameGenerationCamera() = default;

    explicit RtxFrameGenerationCamera(const RtCamera& camera)
      : viewToProjection(camera.getViewToProjection())
      , projectionToView(camera.getProjectionToView())
      , position(camera.getPosition())
      , up(camera.getUp())
      , right(camera.getRight())
      , direction(camera.getDirection()) {
      // Round each direction only after composing and inverting the unjittered transform.
      const Matrix4d reprojection =
        camera.getPreviousViewToProjection() * camera.getViewToPreviousView() * camera.getProjectionToView();
      clipToPreviousClip = reprojection;
      previousClipToClip = inverse(reprojection);

      float offset[2];
      camera.getJittering(offset);
      jitter = Vector2(offset[0], offset[1]);
    }
  };
  static_assert(sizeof(RtxFrameGenerationCamera) <= 512, "Frame generation snapshots must remain compact");
}
