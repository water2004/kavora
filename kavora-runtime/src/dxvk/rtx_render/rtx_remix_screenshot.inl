/*
 * SPDX-FileCopyrightText: 2026 Kavora contributors
 * SPDX-License-Identifier: MIT
 */

void submitExternalCamera(dxvk::DxvkContext* ctx, const convert::ExternalCameraInfo& camera) {
  if (camera.sceneOrigin)
    setExternalSceneOrigin(ctx, *camera.sceneOrigin);
  static_cast<dxvk::RtxContext*>(ctx)->prepareScreenResolution();
  auto* common = ctx->getCommonObjects();
  uint32_t flags = dxvk::RtCamera::UpdateNormal;
  // The average is centred on the pixel. Render its final sample and guides
  // at the same centre so RR receives a consistent footprint and zero jitter.
  if (common->metaComposite().needsCenteredScreenshotGuides())
    flags |= dxvk::RtCamera::DisableJitter;
  common->getSceneManager().getCameraManager()
    .processExternalCamera(camera.type, camera.worldToView, camera.viewToProjection, flags);
}

// CS thread only. The host suspends scene publication and keeps the captured
// assets alive while replaying. Retained geometry already has replay templates.
class OfflineScreenshot {
public:
  static constexpr std::string_view settingsKey = "rtx.accumulation.offlineScreenshot";
  static constexpr std::string_view progressKey = "rtx.accumulation.offlineScreenshotProgress";
  static constexpr uint32_t maxSamples = 512;

  remixapi_ErrorCode start(dxvk::DxvkContext* ctx, uint32_t samples, dxvk::Config config) {
    if (m_options)
      return REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS;

    auto* common = ctx->getCommonObjects();
    const bool rayReconstruction = config.getOption<bool>("rtx.enableRayReconstruction", false);
    const auto profile = static_cast<dxvk::DLSSProfile>(config.getOption<int>("rtx.qualityDLSS", int(dxvk::DLSSProfile::FullResolution)));
    if (profile > dxvk::DLSSProfile::MaxQuality && profile != dxvk::DLSSProfile::FullResolution) {
      return REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS;
    }
    const bool reconstruct = rayReconstruction || profile != dxvk::DLSSProfile::FullResolution;
    if (reconstruct) {
      common->metaNGXContext().waitForInitialization();
    }

    config.setOption("rtx.useDenoiserReferenceMode", true);
    config.setOption("rtx.upscalerType", int(reconstruct ? dxvk::UpscalerType::DLSS : dxvk::UpscalerType::None));
    config.setOption("rtx.qualityDLSS", int(profile));
    config.setOption("rtx.enableDLSSEnhancement", false);
    config.setOption("rtx.clouds.referenceViewScattering", true);
    config.setOption("rtx.accumulation.numberOfFramesToAccumulate", samples);
    config.setOption("rtx.accumulation.blendMode", 0);
    config.setOption("rtx.debugView.debugViewIdx", 0u);
    config.setOption("rtx.postfx.enableMotionBlur", false);
    config.setOption("rtx.animation.timeOverrideMs", float(dxvk::RtxAnimationTime::milliseconds()));

    // At the same priority, layer names sort in ascending order. The screenshot
    // takes precedence over "Quality Presets" and is discarded as a unit.
    constexpr dxvk::RtxOptionLayerKey key { dxvk::kRtxOptionLayerQualityKey.priority, "Offline Screenshot" };
    m_options = dxvk::RtxOptionManager::acquireLayer("", key, 1.0f, 0.1f, true, &config);
    dxvk::RtxOptionManager::applyPendingValues(ctx->getDevice().ptr(), false);
    common->metaComposite().setOfflineScreenshot(samples, reconstruct);
    return REMIXAPI_ERROR_CODE_SUCCESS;
  }

  void stop(dxvk::DxvkContext* ctx) {
    if (!m_options)
      return;
    dxvk::RtxOptionManager::releaseLayer(m_options);
    m_options = nullptr;
    m_sceneRecorded = false;
    m_cameras = {};
    m_draws = {};
    m_lights = {};
    ctx->getCommonObjects()->metaComposite().setOfflineScreenshot(0);
    dxvk::RtxOptionManager::applyPendingValues(ctx->getDevice().ptr(), false);
  }

  void record(const convert::ExternalCameraInfo& camera) {
    if (isRecording())
      m_cameras.push_back(camera);
  }

  void record(const dxvk::ExternalDrawState& draw) {
    if (isRecording())
      m_draws.push_back(draw);
  }

  void record(remixapi_LightHandle light) {
    if (isRecording())
      m_lights.push_back(light);
  }

  void submit(dxvk::DxvkContext* ctx) {
    if (!m_options)
      return;
    if (!m_sceneRecorded) {
      m_sceneRecorded = true;
      // Scene capture publishes derived weather and cloud settings before the first sample.
      dxvk::RtxOptionManager::applyPendingValues(ctx->getDevice().ptr(), false);
      return;
    }
    for (const auto& camera : m_cameras)
      submitExternalCamera(ctx, camera);
    auto* rtxContext = static_cast<dxvk::RtxContext*>(ctx);
    for (const auto& draw : m_draws) {
      auto frameDraw = draw;
      rtxContext->commitExternalGeometryToRT(frameDraw);
    }
    auto& lights = ctx->getCommonObjects()->getSceneManager().getLightManager();
    for (auto light : m_lights)
      lights.addExternalLightInstance(light);
  }

  bool isReplaying() const { return m_sceneRecorded; }

private:
  bool isRecording() const { return m_options && !m_sceneRecorded; }

  const dxvk::RtxOptionLayer* m_options = nullptr;
  bool m_sceneRecorded = false;
  std::vector<convert::ExternalCameraInfo> m_cameras;
  std::vector<dxvk::ExternalDrawState> m_draws;
  std::vector<remixapi_LightHandle> m_lights;
};

OfflineScreenshot s_offlineScreenshot;
