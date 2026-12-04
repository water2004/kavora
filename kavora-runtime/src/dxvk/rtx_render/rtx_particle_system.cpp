/*
* Copyright (c) 2025-2026, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/
#include <optional>

#include "rtx_particle_system.h"
#include "dxvk_device.h"
#include "rtx_render/rtx_shader_manager.h"

#include "rtx/pass/common_binding_indices.h" 
#include "rtx/pass/particles/particle_drag.h"
#include "rtx/pass/particles/particle_spawn_distribution.h"
#include "dxvk_scoped_annotation.h"
#include "dxvk_context.h"
#include "rtx_context.h"
#include "rtx_imgui.h"

#include "../util/util_global_time.h"

#include <rtx_shaders/particle_system_spawn.h>
#include <rtx_shaders/particle_system_spawn_area.h>
#include <rtx_shaders/particle_spawn_areas.h>
#include <rtx_shaders/particle_spawn_areas_finish.h>
#include <rtx_shaders/particle_system_evolve.h>
#include <rtx_shaders/particle_system_generate_geometry.h>
#include "math.h"

namespace dxvk {

  // Defined within an unnamed namespace to ensure unique definition across binary
  namespace {
    class ParticleSystemSpawn : public ManagedShader {
      SHADER_SOURCE(ParticleSystemSpawn, VK_SHADER_STAGE_COMPUTE_BIT, particle_system_spawn)

        BINDLESS_ENABLED()

        BEGIN_PARAMETER()
        COMMON_RAYTRACING_BINDINGS

        CONSTANT_BUFFER(PARTICLE_SYSTEM_BINDING_CONSTANTS)

        STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXT_PARTICLE_MAPPING_INPUT)
        STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT)
        SAMPLER2D(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT)

        RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT_OUTPUT)
        END_PARAMETER()
    };

    class ParticleSystemSpawnArea : public ManagedShader {
      SHADER_SOURCE(ParticleSystemSpawnArea, VK_SHADER_STAGE_COMPUTE_BIT, particle_system_spawn_area)
      BINDLESS_ENABLED()
      BEGIN_PARAMETER()
      COMMON_RAYTRACING_BINDINGS
      CONSTANT_BUFFER(PARTICLE_SYSTEM_BINDING_CONSTANTS)
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXT_PARTICLE_MAPPING_INPUT)
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT)
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_AREAS_INPUT)
      SAMPLER2D(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT)
      RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT_OUTPUT)
      END_PARAMETER()
    };

    class ParticleSpawnAreas : public ManagedShader {
      SHADER_SOURCE(ParticleSpawnAreas, VK_SHADER_STAGE_COMPUTE_BIT, particle_spawn_areas)
      BINDLESS_ENABLED()
      PUSH_CONSTANTS(uvec4)
      BEGIN_PARAMETER()
      COMMON_RAYTRACING_BINDINGS
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT)
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_AREA_JOBS)
      RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_AREAS_OUTPUT)
      END_PARAMETER()
    };

    class ParticleSpawnAreasFinish : public ManagedShader {
      SHADER_SOURCE(ParticleSpawnAreasFinish, VK_SHADER_STAGE_COMPUTE_BIT, particle_spawn_areas_finish)
      PUSH_CONSTANTS(uvec4)
      BEGIN_PARAMETER()
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT)
      STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_AREA_JOBS)
      RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_AREAS_OUTPUT)
      END_PARAMETER()
    };

    class ParticleSystemEvolve : public ManagedShader {
      SHADER_SOURCE(ParticleSystemEvolve, VK_SHADER_STAGE_COMPUTE_BIT, particle_system_evolve)

        BINDLESS_ENABLED()

        BEGIN_PARAMETER()
        COMMON_RAYTRACING_BINDINGS

        CONSTANT_BUFFER(PARTICLE_SYSTEM_BINDING_CONSTANTS)

        TEXTURE2D(PARTICLE_SYSTEM_BINDING_PREV_WORLD_POSITION_INPUT)
        TEXTURE2D(PARTICLE_SYSTEM_BINDING_PREV_PRIMARY_SCREEN_SPACE_MOTION_INPUT)
        SAMPLER2D(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT)

        RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT_OUTPUT)
        RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_COUNTER_OUTPUT)
        END_PARAMETER()
    };

    class ParticleSystemGenerateGeometry : public ManagedShader {
      SHADER_SOURCE(ParticleSystemGenerateGeometry, VK_SHADER_STAGE_COMPUTE_BIT, particle_system_generate_geometry)

        BINDLESS_ENABLED()

        BEGIN_PARAMETER()
        COMMON_RAYTRACING_BINDINGS

        CONSTANT_BUFFER(PARTICLE_SYSTEM_BINDING_CONSTANTS)

        STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT)
        STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT)
        SAMPLER2D(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT)

        RW_STRUCTURED_BUFFER(PARTICLE_SYSTEM_BINDING_VERTEX_BUFFER_OUTPUT)
        END_PARAMETER()
    };
    PREWARM_SHADER_PIPELINE(ParticleSystemSpawn);
    PREWARM_SHADER_PIPELINE(ParticleSystemSpawnArea);
    PREWARM_SHADER_PIPELINE(ParticleSpawnAreas);
    PREWARM_SHADER_PIPELINE(ParticleSpawnAreasFinish);
    PREWARM_SHADER_PIPELINE(ParticleSystemEvolve);
    PREWARM_SHADER_PIPELINE(ParticleSystemGenerateGeometry);
  }


  void RtxParticleSystemManager::maxSpeedOnChange(DxvkDevice* device) {

    auto floatToVector3 = [](const GenericValue& src, GenericValue& dest, bool destHasExistingValue) {
      if (!destHasExistingValue) {
        *dest.v3 = Vector3(src.f, src.f, src.f);
        return true;
      }
      return false;
    };

    if (maxSpeed.migrateValuesTo(&maxSpawnVelocityObject(), floatToVector3) &&
        maxSpeed.migrateValuesTo(&maxTargetVelocityObject(), floatToVector3)) {
      maxSpeed.clearFromStrongerLayers(RtxOptionLayer::getDefaultLayer());
      Logger::info("[Deprecated Config] rtx.particles.globalPreset.maxSpeed has been migrated to rtx.particles.globalPreset.maxSpawnVelocity and rtx.particles.globalPreset.maxTargetVelocity."
                   "Please re-save your config to get rid of this message.");
    } 
  }

  RtxParticleSystemManager::ConservativeCounter::ConservativeCounter(DxvkContext* ctx, const uint32_t framesInFlight, const uint32_t upperBound)
    : m_framesInFlight(framesInFlight)
    , m_upperBound(upperBound) {
    const Rc<DxvkDevice>& device = ctx->getDevice();
    DxvkBufferCreateInfo info;
    info.size = sizeof(int);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT  | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    m_countGpu = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - ConservativeCounter Buffer");
    ctx->clearBuffer(m_countGpu, 0, info.size, 0);

    info.size *= framesInFlight;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    m_countsHost = device->createBuffer(info, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - ConservativeCounter HOST Buffer");
    memset(m_countsHost->mapPtr(0), 0, info.size);
  }

  void RtxParticleSystemManager::ConservativeCounter::postSimulation(DxvkContext* ctx, uint32_t frameIdx) {
    // for this to work correct, we must have performed the steps in preSimulation
    assert(m_frameLastCounted == frameIdx);

    // copy the GPU data into host data - will be ready at some future frame
    const uint32_t currentIdx = frameIdx % m_framesInFlight;
    ctx->copyBuffer(m_countsHost, sizeof(int) * currentIdx, m_countGpu, 0, sizeof(int));
  }

  uint32_t RtxParticleSystemManager::ConservativeCounter::preSimulation(DxvkContext* ctx, uint32_t cpuSpawns, uint32_t frameIdx) {
    // only re-read from GPU once per frame slot
    assert(m_frameLastCounted == kInvalidFrameIndex || m_frameLastCounted < frameIdx);

    // read back the GPU-written counter for this slot
    const int* gpuData = reinterpret_cast<int*>(m_countsHost->mapPtr(0));

    // track all GPU subtractions (deaths) between current and previous frame - just in case frames are skipped for some reason
    const uint32_t end = frameIdx;
    const uint32_t begin = std::max(m_frameLastCounted + 1, frameIdx - m_framesInFlight);
    for(uint32_t i = begin ; i<= end ; i++) {
      int gpuDeaths = gpuData[i % m_framesInFlight];
      cachedTotal += gpuDeaths;
    }

    // tally the CPU additions (spawns)
    cachedTotal += cpuSpawns;

    // safety checks to ensure things working as expected
    assert(cachedTotal >= 0);
    assert(cachedTotal <= m_upperBound);

    // clear out the GPU buffer to ready for current frame of simulation data
    ctx->clearBuffer(m_countGpu, 0, sizeof(int), 0);

    // we use this for safety checks
    m_frameLastCounted = frameIdx;

    return cachedTotal;
  }

  RtxParticleSystemManager::RtxParticleSystemManager(DxvkDevice* device)
    : CommonDeviceObject(device) { }

  void RtxParticleSystemManager::showImguiSettings() {
    if (RemixGui::CollapsingHeader("Particle System")) {
      ImGui::PushID("rtx_particles");
      ImGui::Dummy({ 0,2 });
      ImGui::Indent();

      RemixGui::Checkbox("Enable", &enableObject());
      ImGui::BeginDisabled(!enable());
      RemixGui::Checkbox("Enable Spawning", &enableSpawningObject());
      RemixGui::DragFloat("Time Scale", &timeScaleObject(), 0.01f, 0.f, 1.f, "%.2f");

      if (RemixGui::CollapsingHeader("Emitter Discontinuity Lerp Guard", ImGuiTreeNodeFlags_CollapsingHeader)) {
        ImGui::Indent();
        ImGui::PushID("discontinuity_guard");
        RemixGui::Checkbox("Enable", &enableDiscontinuityGuardObject());
        ImGui::BeginDisabled(!enableDiscontinuityGuard());
        RemixGui::DragFloat("Discontinuity Factor", &discontinuityFactorObject(), 0.01f, 1.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        RemixGui::DragFloat("Discontinuity Floor", &discontinuityFloorObject(), 0.01f, 0.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Global Preset", ImGuiTreeNodeFlags_CollapsingHeader)) {
        ImGui::Indent();
        ImGui::TextWrapped("The following settings will be applied to all particle systems created using the texture tagging mechanism.  Particle systems created via USD assets are not affected by these.");
        RemixGui::Separator();

        RemixGui::DragInt("Number of Particles Per Material", &numberOfParticlesPerMaterialObject(), 0.1f, 1, 10000000);

        const auto colourPickerOpts = ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_DisplayRGB;
        if (RemixGui::CollapsingHeader("Spawn", ImGuiTreeNodeFlags_CollapsingHeader | ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::Indent();
          ImGui::PushID("spawn");
          RemixGui::DragInt("Spawn Rate Per Second", &spawnRatePerSecondObject(), 0.1f, 0, 100000);
          RemixGui::DragFloat("Burst Duration (s)", &spawnBurstDurationObject(), 0.1f, 0.f, 100000.f, "%.2f");
          RemixGui::Separator();
          RemixGui::Checkbox("Use Spawn Texture Coordinates", &useSpawnTexcoordsObject());
          RemixGui::Separator();
          RemixGui::InputFloat3("Max Velocity", &maxSpawnVelocityObject());
          RemixGui::DragFloat("Initial Velocity From Motion", &initialVelocityFromMotionObject(), 0.01f, -5000.f, 5000.f, "%.2f");
          RemixGui::DragFloat("Initial Velocity From Normal", &initialVelocityFromNormalObject(), 0.01f, -5000.f, 5000.f, "%.2f");
          RemixGui::DragFloat("Initial Velocity Cone Angle", &initialVelocityConeAngleDegreesObject(), 0.01f, 0.f, 180.f, "%.2f");
          RemixGui::DragFloat("Initial Rotation Deviation", &initialRotationDeviationDegreesObject(), 0.01f, 0.f, 180.f, "%.2f");
          RemixGui::Separator();
          RemixGui::DragFloat("Min Life", &minParticleLifeObject(), 0.01f, 0.01f, 1000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::DragFloat("Max Life", &maxParticleLifeObject(), 0.01f, 0.01f, 1000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::Separator();
          RemixGui::DragFloat2("Min Size", &minSpawnSizeObject(), 0.01f, 0.01f, 100.f, "%.2f");
          RemixGui::DragFloat2("Max Size", &maxSpawnSizeObject(), 0.01f, 0.01f, 100.f, "%.2f");;
          RemixGui::DragFloat("Min Rotation Speed", &minSpawnRotationSpeedObject(), 0.01f, -100.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::DragFloat("Max Rotation Speed", &maxSpawnRotationSpeedObject(), 0.01f, -100.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::ColorPicker4("Minimum Color Tint", &minSpawnColorObject(), colourPickerOpts);
          RemixGui::ColorPicker4("Maximum Color Tint", &maxSpawnColorObject(), colourPickerOpts);
          ImGui::PopID();
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Target", ImGuiTreeNodeFlags_CollapsingHeader | ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::Indent();
          ImGui::PushID("target");
          RemixGui::InputFloat3("Max Velocity", &maxTargetVelocityObject());
          RemixGui::DragFloat2("Min Size", &minTargetSizeObject(), 0.01f, 0.01f, 100.f, "%.2f");
          RemixGui::DragFloat2("Max Size", &maxTargetSizeObject(), 0.01f, 0.01f, 100.f, "%.2f");
          RemixGui::DragFloat("Min Rotation Speed", &minTargetRotationSpeedObject(), 0.01f, -1000.f, 1000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::DragFloat("Max Rotation Speed", &maxTargetRotationSpeedObject(), 0.01f, -1000.f, 1000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::ColorPicker4("Minimum Color Tint", &minTargetColorObject(), colourPickerOpts);
          RemixGui::ColorPicker4("Maximum Color Tint", &maxTargetColorObject(), colourPickerOpts);
          ImGui::PopID();
          ImGui::Unindent();
        }

        if (ImGui::CollapsingHeader("Simulation", ImGuiTreeNodeFlags_CollapsingHeader | ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::Indent();
          RemixGui::DragFloat("Gravity Force", &gravityForceObject(), 0.01f, -1000.f, 1000.f, "%.2f");
          ImGui::BeginDisabled();
          RemixGui::DragFloat("Max Speed", &maxSpeedObject(), 0.01f, 0.f, 100000.f, "%.2f");
          ImGui::EndDisabled();
          RemixGui::DragFloat("Drag Coefficient", &dragCoefficientObject(), 0.01f, 0.f, 100.f, "%.2f");

          if (ImGui::CollapsingHeader("Attractor", ImGuiTreeNodeFlags_CollapsingHeader | ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Indent();
            RemixGui::InputFloat3("Position", &attractorPositionObject());
            RemixGui::InputFloat("Radius", &attractorRadiusObject());
            RemixGui::InputFloat("Force", &attractorForceObject());
            ImGui::Unindent();
          }

          if (ImGui::CollapsingHeader("Restrict Motion", ImGuiTreeNodeFlags_CollapsingHeader | ImGuiTreeNodeFlags_DefaultOpen)) {
            RemixGui::Checkbox("X", &restrictVelocityXObject());
            RemixGui::Checkbox("Y", &restrictVelocityYObject());
            RemixGui::Checkbox("Z", &restrictVelocityZObject());
          }

          RemixGui::Checkbox("Enable Particle World Collisions", &enableCollisionDetectionObject());
          ImGui::BeginDisabled(!enableCollisionDetection());
          RemixGui::DragFloat("Collision Restitution", &collisionRestitutionObject(), 0.01f, 0.f, 1.f, "%.2f");
          RemixGui::DragFloat("Collision Thickness", &collisionThicknessObject(), 0.01f, 0.f, 10000.f, "%.2f");
          {
            static auto collisionModeCombo = RemixGui::ComboWithKey<ParticleCollisionMode>(
              "Collision Mode",
              RemixGui::ComboWithKey<ParticleCollisionMode>::ComboEntries { {
                {ParticleCollisionMode::Bounce, "Bounce"},
                {ParticleCollisionMode::Stop, "Stop"},
                {ParticleCollisionMode::Kill, "Kill"},
            } });
            collisionModeCombo.getKey(&collisionModeObject());
          }

          ImGui::EndDisabled();

          RemixGui::Checkbox("Simulate Turbulence", &useTurbulenceObject());
          ImGui::BeginDisabled(!useTurbulence());
          RemixGui::DragFloat("Turbulence Force", &turbulenceForceObject(), 0.01f, 0.f, 1000.f, "%.2f");
          RemixGui::DragFloat("Turbulence Frequency", &turbulenceFrequencyObject(), 0.01f, 0.f, 10.f, "%.2f");
          ImGui::EndDisabled();
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Visual", ImGuiTreeNodeFlags_DefaultOpen)) {
          RemixGui::Checkbox("Align Particles with Velocity", &alignParticlesToVelocityObject());
          RemixGui::Checkbox("Enable Motion Trail", &enableMotionTrailObject());
          ImGui::BeginDisabled(!enableMotionTrail());
          RemixGui::DragFloat("Motion Trail Length Multiplier", &motionTrailMultiplierObject(), 0.01f, 0.001f, 10000.f, "%.2f");
          ImGui::EndDisabled();
          {
            static auto billboardTypeCombo = RemixGui::ComboWithKey<ParticleBillboardType>(
              "Billboard Type",
              RemixGui::ComboWithKey<ParticleBillboardType>::ComboEntries { {
                {ParticleBillboardType::FaceCamera_Spherical, "Classic billboard"},
                {ParticleBillboardType::FaceCamera_UpAxisLocked, "Cylindrical billboard (fix up axis)"},
                {ParticleBillboardType::FaceWorldUp, "Horizontal plane (face up axis)"},
                {ParticleBillboardType::FaceCamera_Position, "Face camera position"},
            } });
            billboardTypeCombo.getKey(&billboardTypeObject());
          }

          {
            static auto billboardTypeCombo = RemixGui::ComboWithKey<ParticleSpriteSheetMode>(
              "Sprite Sheet Type",
              RemixGui::ComboWithKey<ParticleSpriteSheetMode>::ComboEntries { {
                {ParticleSpriteSheetMode::UseMaterialSpriteSheet, "Prefer Material (Default)"},
                {ParticleSpriteSheetMode::OverrideMaterial_Lifetime, "Particle Lifetime"},
                {ParticleSpriteSheetMode::OverrideMaterial_Random, "Select Random"},
            } });
            billboardTypeCombo.getKey(&spriteSheetModeObject());
          }

          {
            static auto randomAxisFlipeCombo = RemixGui::ComboWithKey<ParticleRandomFlipAxis>(
              "Random Axis Flipping",
              RemixGui::ComboWithKey<ParticleRandomFlipAxis>::ComboEntries { {
                {ParticleRandomFlipAxis::None, "None"},
                {ParticleRandomFlipAxis::Horizontal, "Horizontal"},
                {ParticleRandomFlipAxis::Vertical, "Vertical"},
                {ParticleRandomFlipAxis::Both, "Both"},
            } });
            randomAxisFlipeCombo.getKey(&randomFlipAxisObject());
          }

          ImGui::Unindent();
        }
        ImGui::Unindent();
      }
      ImGui::Unindent();
      ImGui::EndDisabled();
      ImGui::PopID();
    }
  }

  void RtxParticleSystemManager::setupConstants(RtxContext* ctx, ParticleSystemConstants& constants) {
    ScopedCpuProfileZone();
    const RtCamera& camera = ctx->getSceneManager().getCamera();
    constants.viewToWorld = camera.getViewToWorld();
    constants.prevWorldToProjection = camera.getPreviousViewToProjection() * camera.getPreviousWorldToView();
    const auto origin = ctx->getSceneManager().getSceneOrigin();
    const auto previousOrigin = ctx->getSceneManager().getPreviousSceneOrigin();
    constants.previousSceneOffset = vec2(float(int64_t(previousOrigin.x) - origin.x),
                                         float(int64_t(previousOrigin.y) - origin.y));
    constants.worldToProjection = camera.getViewToProjection() * camera.getWorldToView();

    constants.renderingWidth = ctx->getSceneManager().getCamera().m_renderResolution[0];
    constants.renderingHeight = ctx->getSceneManager().getCamera().m_renderResolution[1];

    constants.frameIdx = device()->getCurrentFrameId();

    constants.upDirection.x = ctx->getSceneManager().getSceneUp().x;
    constants.upDirection.y = ctx->getSceneManager().getSceneUp().y;
    constants.upDirection.z = ctx->getSceneManager().getSceneUp().z;
    constants.deltaTimeSecs = std::min(kMinimumParticleLife, GlobalTime::get().deltaTime()) * timeScale();
    constants.invDeltaTimeSecs = constants.deltaTimeSecs > 0 ? (1.f / constants.deltaTimeSecs) : 0.f;
    constants.absoluteTimeSecs = GlobalTime::get().absoluteTimeMs() * 0.001f * timeScale();

    constants.resolveTransparencyThreshold = RtxOptions::resolveTransparencyThreshold();
    constants.minParticleSize = 2.f; // NOTE: In pixels
    constants.sceneScale = RtxOptions::sceneScale();
  }

  // Please re-profile performance if any of these structures change in size.  As a minimum performance requirement, always preserve a 16 byte alignment.
  static_assert(sizeof(GpuParticle) == 12 * 4, "Unexpected, please check perf");
  static_assert(sizeof(GpuParticleSystemDesc) % (4 * 4) == 0, "Unexpected, please check perf");

  RtxParticleSystemDesc RtxParticleSystemManager::createGlobalParticleSystemDesc() {
    RtxParticleSystemDesc desc;
    desc.initialVelocityFromMotion = RtxParticleSystemManager::initialVelocityFromMotion();
    desc.minScreenSize = minScreenSize();
    desc.maxScreenSize = maxScreenSize();
    desc.screenSizeCoverage = screenSizeCoverage();
    desc.spawnBySurfaceArea = spawnBySurfaceArea();
    desc.initialVelocityFromNormal = RtxParticleSystemManager::initialVelocityFromNormal();
    desc.initialVelocityConeAngleDegrees = RtxParticleSystemManager::initialVelocityConeAngleDegrees();
    desc.alignParticlesToVelocity = RtxParticleSystemManager::alignParticlesToVelocity();
    desc.gravityForce = RtxParticleSystemManager::gravityForce();
    desc.useTurbulence = RtxParticleSystemManager::useTurbulence() ? 1 : 0;
    desc.turbulenceFrequency = RtxParticleSystemManager::turbulenceFrequency();
    desc.turbulenceForce = RtxParticleSystemManager::turbulenceForce();
    desc.minTimeToLive = RtxParticleSystemManager::minParticleLife();
    desc.maxTimeToLive = RtxParticleSystemManager::maxParticleLife();
    desc.maxNumParticles = RtxParticleSystemManager::numberOfParticlesPerMaterial();
    desc.minSpawnRotationSpeed = RtxParticleSystemManager::minSpawnRotationSpeed();
    desc.useSpawnTexcoords = RtxParticleSystemManager::useSpawnTexcoords() ? 1 : 0;
    desc.enableCollisionDetection = RtxParticleSystemManager::enableCollisionDetection() ? 1 : 0;
    desc.alignParticlesToVelocity = RtxParticleSystemManager::alignParticlesToVelocity() ? 1 : 0;
    desc.collisionRestitution = RtxParticleSystemManager::collisionRestitution();
    desc.collisionThickness = RtxParticleSystemManager::collisionThickness();
    desc.enableMotionTrail = RtxParticleSystemManager::enableMotionTrail() ? 1 : 0;
    desc.motionTrailMultiplier = RtxParticleSystemManager::motionTrailMultiplier();
    desc.spawnRatePerSecond = (float) RtxParticleSystemManager::spawnRatePerSecond();
    desc.hideEmitter = 0;
    desc.billboardType = RtxParticleSystemManager::billboardType();
    desc.spriteSheetMode = RtxParticleSystemManager::spriteSheetMode();
    desc.spriteSheetCols = 1;
    desc.spriteSheetRows = 1;
    desc.collisionMode = RtxParticleSystemManager::collisionMode();
    desc.attractorPosition = RtxParticleSystemManager::attractorPosition();
    desc.attractorForce = RtxParticleSystemManager::attractorForce();
    desc.attractorRadius = RtxParticleSystemManager::attractorRadius();
    desc.dragCoefficient = RtxParticleSystemManager::dragCoefficient();
    desc.spawnBurstDuration = RtxParticleSystemManager::spawnBurstDuration();
    desc.restrictVelocityX = RtxParticleSystemManager::restrictVelocityX();
    desc.restrictVelocityY = RtxParticleSystemManager::restrictVelocityY();
    desc.restrictVelocityZ = RtxParticleSystemManager::restrictVelocityZ();
    desc.randomFlipAxis = RtxParticleSystemManager::randomFlipAxis();
    desc.initialRotationDeviationDegrees = RtxParticleSystemManager::initialRotationDeviationDegrees();

    // Convert spawn/target RTX_OPTIONS to animated vector format (spawn at index 0, target at index 1)
    const Vector4& minSpawn = RtxParticleSystemManager::minSpawnColor();
    const Vector4& maxSpawn = RtxParticleSystemManager::maxSpawnColor();
    const Vector4& minTarget = RtxParticleSystemManager::minTargetColor();
    const Vector4& maxTarget = RtxParticleSystemManager::maxTargetColor();
    desc.minColor = { vec4(minSpawn.x, minSpawn.y, minSpawn.z, minSpawn.w), vec4(minTarget.x, minTarget.y, minTarget.z, minTarget.w) };
    desc.maxColor = { vec4(maxSpawn.x, maxSpawn.y, maxSpawn.z, maxSpawn.w), vec4(maxTarget.x, maxTarget.y, maxTarget.z, maxTarget.w) };

    const Vector2& minSpawnSz = RtxParticleSystemManager::minSpawnSize();
    const Vector2& maxSpawnSz = RtxParticleSystemManager::maxSpawnSize();
    const Vector2& minTargetSz = RtxParticleSystemManager::minTargetSize();
    const Vector2& maxTargetSz = RtxParticleSystemManager::maxTargetSize();
    desc.minSize = { vec2(minSpawnSz.x, minSpawnSz.y), vec2(minTargetSz.x, minTargetSz.y) };
    desc.maxSize = { vec2(maxSpawnSz.x, maxSpawnSz.y), vec2(maxTargetSz.x, maxTargetSz.y) };

    desc.minRotationSpeed = { RtxParticleSystemManager::minSpawnRotationSpeed(), RtxParticleSystemManager::minTargetRotationSpeed() };
    desc.maxRotationSpeed = { RtxParticleSystemManager::maxSpawnRotationSpeed(), RtxParticleSystemManager::maxTargetRotationSpeed() };

    const Vector3& maxSpawnVel = RtxParticleSystemManager::maxSpawnVelocity();
    const Vector3& maxTargetVel = RtxParticleSystemManager::maxTargetVelocity();
    desc.maxVelocity = { vec3(maxSpawnVel.x, maxSpawnVel.y, maxSpawnVel.z), vec3(maxTargetVel.x, maxTargetVel.y, maxTargetVel.z) };

    return desc;
  }

  bool RtxParticleSystemManager::fetchParticleSystem(DxvkContext* ctx, const DrawCallState& drawCallState, RtxParticleSystemDesc desc, const MaterialData& renderMaterialData, ParticleSystem** materialSystem) {
    ScopedCpuProfileZone();
    if (desc.maxNumParticles == 0) {
      return false;
    }

    // Update spritesheet data in the particle system with that of the material
    bool disableMaterialSpriteSheet = false;
    if (desc.spriteSheetMode != ParticleSpriteSheetMode::UseMaterialSpriteSheet) {
      uint8_t unused;
      renderMaterialData.getSpriteSheetData(desc.spriteSheetRows, desc.spriteSheetCols, unused);
      disableMaterialSpriteSheet = true;
    }

    // Game and Remix API emitters get separate systems because the particle draw inherits the emitter's isExternalDraw.
    const XXH64_hash_t particleSystemHash = XXH3_64bits_withSeed(&drawCallState.isExternalDraw, sizeof(drawCallState.isExternalDraw),
                                                                 drawCallState.getMaterialData().getHash() ^ desc.calcHash());

    auto materialSystemIt = m_particleSystems.find(particleSystemHash);
    if (materialSystemIt == m_particleSystems.end()) {
      // Strip out any custom particle defined in the target material to avoid creating duplicated, nested systems.
      MaterialData particleRenderMaterial(renderMaterialData);
      particleRenderMaterial.m_particleSystem = std::nullopt;

      if(disableMaterialSpriteSheet) {
        // Disable the material spritesheet
        particleRenderMaterial.setSpriteSheetData(1, 1, 0);

        // The particle UVs already select a sprite, so a material texture transform would sample the wrong part of the atlas.
        particleRenderMaterial.resetTextureTransform();
      }

      auto pNewParticleSystem = std::make_shared<ParticleSystem>(desc, particleRenderMaterial, drawCallState.getMaterialData(), drawCallState.getCategoryFlags(), drawCallState.isExternalDraw, m_particleSystemCounter++);

      pNewParticleSystem->allocStaticBuffers(ctx);
      auto insertResult = m_particleSystems.insert({ particleSystemHash, pNewParticleSystem });
      materialSystemIt = insertResult.first;
    }

    (*materialSystem) = materialSystemIt->second.get();

    return true;
  }

  uint32_t RtxParticleSystemManager::getNumberOfParticlesToSpawn(ParticleSystem* particleSystem, const DrawCallState& drawCallState) {
    ScopedCpuProfileZone();

    const auto& desc = particleSystem->context.desc;
    const float spawnRate = desc.spawnRatePerSecond;
    const float burstSeconds = desc.spawnBurstDuration;

    // How much time does this spawn step represent?
    float effectiveElapsedSecs = 0.0f;

    if (burstSeconds <= 0.0f) {
      // Continuous mode
      effectiveElapsedSecs = GlobalTime::get().deltaTime();
    } else {
      // Burst mode (only spawn when enough time has passed since last burst)
      const uint64_t nowMs = GlobalTime::get().absoluteTimeMs();
      const uint64_t burstMs = (uint64_t)(burstSeconds * 1000);

      uint64_t elapsedMs;
      if (particleSystem->lastSpawnTimeMs == 0u) {
        // First burst: pretend one full burst interval has elapsed
        elapsedMs = burstMs;
      } else {
        elapsedMs = nowMs - particleSystem->lastSpawnTimeMs;
      }

      // Not time for a new burst yet
      if (elapsedMs < burstMs) {
        return 0;
      }

      float elapsedSecs = elapsedMs * 0.001f;

      // Clamp to avoid absurd bursts after long stalls
      effectiveElapsedSecs = std::min(elapsedSecs, burstSeconds * 4.0f);

      // Record time of this burst window (even if we later emit 0 due to capacity)
      particleSystem->lastSpawnTimeMs = nowMs;
    }

    float lambda = spawnRate * effectiveElapsedSecs;

    // Poisson dist won't work well with these values (inf loop)
    if (isnan(lambda) || lambda <= 0.0f) {
      return 0;
    }

    std::poisson_distribution<uint32_t> distribution(lambda);
    uint32_t numParticles = std::min(distribution(particleSystem->generator), desc.maxNumParticles);

    // Capacity checks
    if (particleSystem->context.particleCount + particleSystem->context.spawnParticleCount + numParticles >= desc.maxNumParticles) {
      return 0;
    }

    // Don't allow wraparound: CPU and GPU are implicitly synchronized, and this would allow the CPU to jump ahead.
    if (particleSystem->context.particleHeadOffset + numParticles >= desc.maxNumParticles) {
      numParticles = desc.maxNumParticles - particleSystem->context.particleHeadOffset;
    }

    return numParticles;
  }

  void RtxParticleSystemManager::spawnParticles(DxvkContext* ctx, const RtxParticleSystemDesc& desc, const RtInstance& instance, const DrawCallState& drawCallState, const MaterialData& renderMaterialData) {
    ScopedCpuProfileZone();
    if (!enable() || !enableSpawning()) {
      return;
    }

    m_initialized = true;

    ParticleSystem* particleSystem = nullptr;
    if (!fetchParticleSystem(ctx, drawCallState, desc, renderMaterialData, &particleSystem)) {
      return;
    }

    uint32_t numParticles = 0;

    const bool isNumParticlesConstant = particleSystem->context.desc.spawnRatePerSecond >= particleSystem->context.desc.maxNumParticles;
    if (isNumParticlesConstant) {
      numParticles = particleSystem->context.desc.maxNumParticles - particleSystem->context.spawnParticleCount;
    } else {
      numParticles = getNumberOfParticlesToSpawn(particleSystem, drawCallState);
    }

    if (numParticles == 0 || m_spawnContexts.size() > UINT16_MAX) {
      return;
    }

    assert (isNumParticlesConstant || (particleSystem->context.particleHeadOffset + numParticles) <= particleSystem->context.desc.maxNumParticles);

    // Register the spawn context data
    SpawnContext spawnCtx;
    spawnCtx.numberOfParticles = numParticles;
    spawnCtx.particleOffset = particleSystem->context.particleHeadOffset;
    spawnCtx.instanceId = instance.getVectorIdx();
    spawnCtx.instanceIdentity = instance.getCacheIdentity();
    spawnCtx.areaWeighted = particleSystem->context.desc.spawnBySurfaceArea;

    // Update material specific counters
    particleSystem->context.particleHeadOffset += numParticles;
    particleSystem->context.spawnParticleCount += numParticles;

    // Map the particles to a context for spawn
    particleSystem->spawnContextParticleMap.insert(particleSystem->spawnContextParticleMap.end(), spawnCtx.numberOfParticles, m_spawnContexts.size());
    assert(particleSystem->spawnContextParticleMap.size() <= particleSystem->context.desc.maxNumParticles);

    // Mark the time 
    particleSystem->lastSpawnTimeMs = GlobalTime::get().absoluteTimeMs();

    // Track this spawn context by copying off
    m_spawnContexts.emplace_back(std::move(spawnCtx));
  }

  void RtxParticleSystemManager::simulate(RtxContext* ctx) {
    if (!enable() || !m_initialized) {
      m_spawnContexts.clear();
      m_particleSystems.clear();
      m_spawnAreaCache.clear();
      m_freeSpawnAreas.clear();
      m_spawnAreaEnd = 0;
      m_spawnAreas = nullptr;
      m_spawnAreaJobs = nullptr;
      m_spawnAreaBudgetWarning = false;
      m_spawnContextsBuffer = nullptr;
      return;
    }

    ScopedGpuProfileZone(ctx, "Rtx Particle Simulation");

    allocStaticBuffers(ctx);

    // If we have particles to simulate...
    if (m_particleSystems.size()) {
      writeSpawnContextsToGpu(ctx);

      ParticleSystemConstants constants;
      setupConstants(ctx, constants);

      Rc<DxvkImageView> cloudNoiseLut = ctx->getResourceManager().getCloudBaseLut();

      ctx->bindResourceView(BINDING_VALUE_NOISE_SAMPLER, ctx->getResourceManager().getValueNoiseLut(ctx), nullptr);
      Rc<DxvkSampler> valueNoiseSampler = ctx->getResourceManager().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_REPEAT);
      ctx->bindResourceSampler(BINDING_VALUE_NOISE_SAMPLER, valueNoiseSampler);
      ctx->bindResourceView(BINDING_CLOUD_BASE_SAMPLER, cloudNoiseLut, nullptr);
      ctx->bindResourceSampler(BINDING_CLOUD_BASE_SAMPLER, valueNoiseSampler);
      ctx->bindResourceView(BINDING_CLOUD_DETAIL_SAMPLER, ctx->getResourceManager().getCloudDetailLut(), nullptr);
      Rc<DxvkSampler> cloudNoiseSampler = ctx->getResourceManager().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_REPEAT);
      ctx->bindResourceSampler(BINDING_CLOUD_DETAIL_SAMPLER, cloudNoiseSampler);
      ctx->bindResourceView(BINDING_CLOUD_WEATHER_SAMPLER, ctx->getResourceManager().getCloudWeatherLut(), nullptr);
      ctx->bindResourceSampler(BINDING_CLOUD_WEATHER_SAMPLER, cloudNoiseSampler);

      const auto& rtOutput = ctx->getResourceManager().getRaytracingOutput();
      ctx->bindResourceView(PARTICLE_SYSTEM_BINDING_PREV_WORLD_POSITION_INPUT,
                            rtOutput.getPreviousPrimaryWorldPositionWorldTriangleNormal().view(Resources::AccessType::Read,
                                                                                               rtOutput.getPreviousPrimaryWorldPositionWorldTriangleNormal().matchesWriteFrameIdx(constants.frameIdx - 1)), nullptr);
      ctx->bindResourceView(PARTICLE_SYSTEM_BINDING_PREV_PRIMARY_SCREEN_SPACE_MOTION_INPUT,
                            rtOutput.m_primaryScreenSpaceMotionVector.view, nullptr);
      const uint32_t frameIdx = ctx->getDevice()->getCurrentFrameId();

      for (auto& system : m_particleSystems) {
        auto& conservativeCount = system.second->getCounter();

        GpuParticleSystem& particleSystem = system.second->context;

        const bool isNumParticlesConstant = particleSystem.desc.spawnRatePerSecond >= particleSystem.desc.maxNumParticles;

        if (isNumParticlesConstant) {
          particleSystem.simulateParticleCount = particleSystem.desc.maxNumParticles;
          particleSystem.particleCount = particleSystem.desc.maxNumParticles;
          particleSystem.spawnParticleCount = particleSystem.desc.maxNumParticles;
          particleSystem.particleHeadOffset = particleSystem.desc.maxNumParticles;
          particleSystem.particleTailOffset = 0;
          particleSystem.spawnParticleOffset = 0;
        } else {
          // Update some constants on the system based on our counters
          particleSystem.particleCount = conservativeCount->preSimulation(ctx, particleSystem.spawnParticleCount, frameIdx);

          const uint32_t max = particleSystem.desc.maxNumParticles;
          const uint32_t head = particleSystem.particleHeadOffset;

          particleSystem.particleTailOffset = (head + max - particleSystem.particleCount) % max;
          particleSystem.simulateParticleCount = (particleSystem.particleCount - particleSystem.spawnParticleCount);
        }

        if (particleSystem.particleCount == 0) {
          if (!isNumParticlesConstant) {
            conservativeCount->postSimulation(ctx, frameIdx);
          }
          continue;
        }

        // Finalize some constants to the GPU data
        constants.particleSystem = particleSystem;
        if (particleSystem.simulateParticleCount > 0) {
          const auto drag = particleDragStep(particleSystem.desc.dragCoefficient, constants.deltaTimeSecs);
          constants.dragVelocityScale = drag.velocityScale;
          constants.dragVelocityIntegral = drag.velocityIntegral;
          constants.dragAccelerationIntegral = drag.accelerationIntegral;
        }

        assert(particleSystem.particleCount >= particleSystem.spawnParticleCount);

        // Update CB
        const DxvkBufferSliceHandle cSlice = m_cb->allocSlice();
        ctx->invalidateBuffer(m_cb, cSlice);
        ctx->writeToBuffer(m_cb, 0, sizeof(ParticleSystemConstants), &constants);
        ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_CONSTANTS, DxvkBufferSlice(m_cb));

        ctx->bindResourceSampler(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT, ctx->getResourceManager().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
        ctx->bindResourceView(PARTICLE_SYSTEM_BINDING_ANIMATION_DATA_INPUT, system.second->getAnimationDataTexture(), nullptr);

        DxvkBarrierControlFlags barrierControl;

        // Disable barriers for write after writes - we ensure particle implementation complies with this optimization, 
        //  since we write to particle buffer from both the spawning and evolve kernels, but only ever to unique slots
        //  of the buffer.
        if (!isNumParticlesConstant) {
          barrierControl.set(DxvkBarrierControl::IgnoreWriteAfterWrite);
        }

        ctx->setBarrierControl(barrierControl);

        // Handle spawning
        if (particleSystem.spawnParticleCount > 0) {
          const VkExtent3D workgroups = util::computeBlockCount(VkExtent3D { particleSystem.spawnParticleCount, 1, 1 }, VkExtent3D { 128, 1, 1 });

          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT, DxvkBufferSlice(m_spawnContextsBuffer));
          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXT_PARTICLE_MAPPING_INPUT, DxvkBufferSlice(system.second->getSpawnContextMappingBuffer()));
          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT_OUTPUT, DxvkBufferSlice(system.second->getParticlesBuffer()));

          if (particleSystem.desc.spawnBySurfaceArea) {
            ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_AREAS_INPUT,
              DxvkBufferSlice(m_spawnAreas != nullptr ? m_spawnAreas : m_spawnContextsBuffer));
            ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSystemSpawnArea::getShader());
          } else {
            ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSystemSpawn::getShader());
          }

          ctx->dispatch(workgroups.width, workgroups.height, workgroups.depth);
        }

        // Handle simulation updates
        if (particleSystem.simulateParticleCount > 0) {
          const VkExtent3D workgroups = util::computeBlockCount(VkExtent3D { particleSystem.simulateParticleCount, 1, 1 }, VkExtent3D { 128, 1, 1 });

          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT_OUTPUT, DxvkBufferSlice(system.second->getParticlesBuffer()));
          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_COUNTER_OUTPUT, DxvkBufferSlice(system.second->getCounter()->getGpuCountBuffer()));

          ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSystemEvolve::getShader());

          ctx->dispatch(workgroups.width, workgroups.height, workgroups.depth);
        }

        // Handle geometry creation - note, should move this into own loop (barrier latency)
        {
          const VkExtent3D workgroups = util::computeBlockCount(VkExtent3D { particleSystem.particleCount, 1, 1 }, VkExtent3D { 128, 1, 1 });

          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_PARTICLES_BUFFER_INPUT, DxvkBufferSlice(system.second->getParticlesBuffer()));
          ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_VERTEX_BUFFER_OUTPUT, DxvkBufferSlice(system.second->getVertexBuffer()));

          ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSystemGenerateGeometry::getShader());

          ctx->dispatch(workgroups.width, workgroups.height, workgroups.depth);
        }

        ctx->setBarrierControl(DxvkBarrierControlFlags());

        // FIX (stale over-draw ghost): the geometry pass above generated exactly particleCount quads into
        // [0, particleCount). But submitDrawState() runs before this simulate() and computes a conservative
        // draw count = particleCount(prev frame) + spawnParticleCount >= particleCount, so the draw renders a
        // trailing band of quads in [particleCount, drawCount) that this frame never wrote -> STALE geometry
        // left in the vertex buffer from earlier frames (the ghost blob). Zero that tail every frame so any
        // over-drawn quad is degenerate (zero-area, alpha 0) and rasterizes to nothing. Live and freshly
        // spawned quads live in [0, particleCount) and are untouched, so no particle is ever dropped.
        if (particleSystem.particleCount < particleSystem.desc.maxNumParticles) {
          const VkDeviceSize vstride = VkDeviceSize(sizeof(ParticleVertex)) * system.second->getVerticesPerParticle();
          const VkDeviceSize clearOffset = VkDeviceSize(particleSystem.particleCount) * vstride;
          const VkDeviceSize clearSize = VkDeviceSize(particleSystem.desc.maxNumParticles - particleSystem.particleCount) * vstride;
          ctx->clearBuffer(system.second->getVertexBuffer(), clearOffset, clearSize, 0);
        }

        if (!isNumParticlesConstant) {
          conservativeCount->postSimulation(ctx, ctx->getDevice()->getCurrentFrameId());
        }
      }
    }

    prepareForNextFrame();
  }

  Matrix4 RtxParticleSystemManager::resolveSpawnPrevTransform(const RtInstance& instance, const Matrix4& currTransform, const Matrix4& prevTransform, const uint32_t currentFrameId) {
    if (!enableDiscontinuityGuard() || instance.getId() == kInvalidInstanceId) {
      return prevTransform;
    }

    RtInstance::EmitterMotionState& motion = instance.getEmitterMotionState();

    // Update once per frame, even if the emitter has multiple spawn contexts this frame.
    if (motion.lastFrame != currentFrameId) {
      const Vector3 gap = currTransform[3].xyz() - prevTransform[3].xyz();

      // No recent history (first occurrence, or resumed after the guard was off / the emitter paused
      // spawning): seed instead of snapping, so a stale average can't trigger a false discontinuity.
      constexpr uint32_t kStaleEmitterFrames = 8u;
      const bool stale = motion.lastFrame == kInvalidFrameIndex ||
                         (currentFrameId - motion.lastFrame) > kStaleEmitterFrames;

      if (stale) {
        motion.velocityMovingAverage = Vector3(0.f);
        motion.discontinuity = false;
      } else {
        const Vector3 velocityMovingAverage = motion.velocityMovingAverage;
        const float residual = length(gap - velocityMovingAverage);
        const float threshold = discontinuityFactor() *
                                (length(velocityMovingAverage) + discontinuityFloor() * RtxOptions::sceneScale());
        motion.discontinuity = residual > threshold;

        // Add the gap into the average, clamped so one big jump can't dominate it.
        const float gapLen = length(gap);
        const Vector3 foldGap = (gapLen > threshold && gapLen > 0.f) ? gap * (threshold / gapLen) : gap;
        motion.velocityMovingAverage = velocityMovingAverage * 0.8f + foldGap * 0.2f;
      }

      motion.lastFrame = currentFrameId;
    }

    return motion.discontinuity ? currTransform : prevTransform;
  }

  void RtxParticleSystemManager::releaseSpawnArea(SpawnAreaRange range) {
    auto next = std::lower_bound(m_freeSpawnAreas.begin(), m_freeSpawnAreas.end(), range.offset,
      [](const SpawnAreaRange& free, uint32_t offset) { return free.offset < offset; });
    if (next != m_freeSpawnAreas.begin()) {
      const auto previous = std::prev(next);
      if (previous->offset + previous->length == range.offset) {
        range.offset = previous->offset;
        range.length += previous->length;
        next = m_freeSpawnAreas.erase(previous);
      }
    }
    if (next != m_freeSpawnAreas.end() && range.offset + range.length == next->offset) {
      range.length += next->length;
      next = m_freeSpawnAreas.erase(next);
    }
    if (range.offset + range.length == m_spawnAreaEnd) {
      m_spawnAreaEnd = range.offset;
    } else {
      m_freeSpawnAreas.insert(next, range);
    }
  }

  uint32_t RtxParticleSystemManager::reserveSpawnArea(uint32_t length) {
    for (auto free = m_freeSpawnAreas.begin(); free != m_freeSpawnAreas.end(); ++free) {
      if (free->length >= length) {
        const uint32_t offset = free->offset;
        free->length -= length;
        free->offset += length;
        if (free->length == 0) {
          m_freeSpawnAreas.erase(free);
        }
        return offset;
      }
    }
    constexpr uint32_t kAreaBudget = (32u << 20) / sizeof(float);
    if (length > kAreaBudget - m_spawnAreaEnd) {
      return kInvalidParticleAreaOffset;
    }
    const uint32_t offset = m_spawnAreaEnd;
    m_spawnAreaEnd += length;
    return offset;
  }

  bool RtxParticleSystemManager::prepareSpawnArea(const RtInstance& instance, GpuSpawnContext& context, uint32_t frameId) {
    if (context.numTriangles == 0 || context.spawnMeshPositionsIdx == BINDING_INDEX_INVALID ||
        context.spawnMeshIndexIdx == BINDING_INDEX_INVALID) {
      return false;
    }

    // The normalized Gram matrix is invariant under translation, rotation and uniform scale.
    const Matrix4& transform = instance.getTransform();
    std::array<double, 6> metric{};
    uint32_t element = 0;
    for (uint32_t a = 0; a < 3; ++a) {
      for (uint32_t b = a; b < 3; ++b) {
        for (uint32_t axis = 0; axis < 3; ++axis) {
          metric[element] += double(transform[a][axis]) * double(transform[b][axis]);
        }
        ++element;
      }
    }
    const double trace = metric[0] + metric[3] + metric[5];
    if (!(trace > 0.0) || !std::isfinite(trace)) {
      return false;
    }
    for (double& value : metric) {
      value /= trace;
    }

    const auto& blas = *instance.getBlas();
    const auto& geometry = blas.modifiedGeometryData;
    const auto positions = geometry.positionBuffer.getDescriptor().buffer;
    const auto indices = geometry.indexBuffer.getDescriptor().buffer;
    const uint64_t source[] = {
      uintptr_t(&blas), blas.frameCreated, blas.frameLastUpdated,
      std::hash<VkBuffer>{}(positions.buffer), positions.offset + geometry.positionBuffer.offsetFromSlice(),
      std::hash<VkBuffer>{}(indices.buffer), indices.offset + geometry.indexBuffer.offsetFromSlice(),
      context.numTriangles, context.indices32bit, context.spawnMeshPositionsOffset, context.spawnMeshPositionsStride
    };
    const auto version = XXH3_64bits(source, sizeof(source));
    const uint32_t length = context.numTriangles + particleAreaBlockCount(context.numTriangles);
    auto cached = m_spawnAreaCache.find(instance.getCacheIdentity());
    if (cached != m_spawnAreaCache.end() && cached->second.range.length != length) {
      releaseSpawnArea(cached->second.range);
      m_spawnAreaCache.erase(cached);
      cached = m_spawnAreaCache.end();
    }
    if (cached == m_spawnAreaCache.end()) {
      const uint32_t offset = reserveSpawnArea(length);
      if (offset == kInvalidParticleAreaOffset) {
        if (!m_spawnAreaBudgetWarning) {
          Logger::warn("Particle area distribution exhausted its 32 MiB cache");
          m_spawnAreaBudgetWarning = true;
        }
        return false;
      }
      CachedSpawnArea entry;
      entry.range = { offset, length };
      cached = m_spawnAreaCache.emplace(instance.getCacheIdentity(), entry).first;
    }

    auto& entry = cached->second;
    context.areaDistributionOffset = entry.range.offset;
    entry.lastUsedFrame = frameId;
    bool valid = version == entry.geometryVersion && metric == entry.metric;
    if (!valid && version == entry.geometryVersion) {
      // Scale the rounding tolerance by a lower bound on the smallest metric eigenvalue.
      // This keeps rigid rotation cacheable without reusing areas across a change to a thin axis.
      auto determinant = [](const std::array<double, 6>& m) {
        return m[0] * (m[3] * m[5] - m[4] * m[4]) -
          m[1] * (m[1] * m[5] - m[2] * m[4]) + m[2] * (m[1] * m[4] - m[2] * m[3]);
      };
      const double tolerance = 1e-6 * std::min(determinant(metric), determinant(entry.metric));
      valid = tolerance > 0.0 && std::equal(metric.begin(), metric.end(), entry.metric.begin(),
        [tolerance](double a, double b) { return std::abs(a - b) <= tolerance; });
    }
    if (!valid) {
      entry.geometryVersion = version;
      entry.metric = metric;
    }
    return !valid;
  }

  void RtxParticleSystemManager::buildSpawnAreas(RtxContext* ctx, const std::vector<uvec2>& jobs, uint32_t buildJobCount) {
    const auto& device = ctx->getDevice();
    const VkDeviceSize requiredBytes = VkDeviceSize(m_spawnAreaEnd) * sizeof(float);
    if (m_spawnAreas == nullptr || m_spawnAreas->info().size < requiredBytes) {
      const VkDeviceSize previousSize = m_spawnAreas != nullptr ? m_spawnAreas->info().size : 0;
      DxvkBufferCreateInfo info;
      info.size = std::min<VkDeviceSize>(32u << 20, std::max({ VkDeviceSize(65536), requiredBytes, previousSize * 2 }));
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      auto next = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "Particle Spawn Area Cache");
      if (previousSize) {
        ctx->copyBuffer(next, 0, m_spawnAreas, 0, previousSize);
      }
      m_spawnAreas = std::move(next);
    }

    const VkDeviceSize jobBytes = VkDeviceSize(jobs.size()) * sizeof(uvec2);
    if (m_spawnAreaJobs == nullptr || m_spawnAreaJobs->info().size < jobBytes) {
      DxvkBufferCreateInfo info;
      const VkDeviceSize previousSize = m_spawnAreaJobs != nullptr ? m_spawnAreaJobs->info().size : 0;
      info.size = std::max({ VkDeviceSize(4096), jobBytes, previousSize * 2 });
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      m_spawnAreaJobs = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "Particle Spawn Area Jobs");
    }

    ctx->writeToBuffer(m_spawnAreaJobs, 0, jobBytes, jobs.data());
    ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_CONTEXTS_INPUT, DxvkBufferSlice(m_spawnContextsBuffer));
    ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_AREA_JOBS, DxvkBufferSlice(m_spawnAreaJobs));
    ctx->bindResourceBuffer(PARTICLE_SYSTEM_BINDING_SPAWN_AREAS_OUTPUT, DxvkBufferSlice(m_spawnAreas));
    const uint32_t maxGroups = device->properties().core.properties.limits.maxComputeWorkGroupCount[0];
    auto dispatch = [&](uint32_t firstJob, uint32_t count) {
      const uint32_t width = std::min(maxGroups, count);
      const uvec4 args{ firstJob, width, count, 0 };
      ctx->pushConstants(0, sizeof(args), &args);
      ctx->dispatch(width, (count + width - 1) / width, 1);
    };
    ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSpawnAreas::getShader());
    dispatch(0, buildJobCount);
    ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, ParticleSpawnAreasFinish::getShader());
    dispatch(buildJobCount, uint32_t(jobs.size()) - buildJobCount);
  }

  void RtxParticleSystemManager::writeSpawnContextsToGpu(RtxContext* ctx) {
    if (!m_spawnContexts.size()) {
      return;
    }

    const uint32_t currentFrameId = ctx->getDevice()->getCurrentFrameId();

    // Align the data
    const auto& instances = ctx->getSceneManager().getInstanceTable();
    std::optional<std::unordered_map<uint64_t, const RtInstance*>> movedEmitters;
    std::vector<GpuSpawnContext> gpuSpawnContexts(m_spawnContexts.size());
    std::vector<uvec2> areaJobs;
    std::vector<uvec2> areaFinalizers;
    for (auto spawnCtxIt = m_spawnContexts.begin(); spawnCtxIt != m_spawnContexts.end(); spawnCtxIt++) {
      const SpawnContext& spawnCtx = *spawnCtxIt;
      const uint32_t contextIdx = spawnCtxIt - m_spawnContexts.begin();
      GpuSpawnContext& gpuCtx = gpuSpawnContexts[contextIdx];

      const RtInstance* pTargetInstance = spawnCtx.instanceId < instances.size() ? instances[spawnCtx.instanceId] : nullptr;
      if (pTargetInstance == nullptr || pTargetInstance->getCacheIdentity() != spawnCtx.instanceIdentity) {
        if (!movedEmitters) {
          movedEmitters.emplace();
          movedEmitters->reserve(instances.size());
          for (const RtInstance* candidate : instances) {
            if (candidate != nullptr) {
              movedEmitters->emplace(candidate->getCacheIdentity(), candidate);
            }
          }
        }
        const auto found = movedEmitters->find(spawnCtx.instanceIdentity);
        pTargetInstance = found != movedEmitters->end() ? found->second : nullptr;
      }

      if (pTargetInstance == nullptr) {
        // Keep the ring reservation and let the spawn shader reject this context.
        memset(&gpuCtx, 0, sizeof(GpuSpawnContext));
        continue;
      }

      const Matrix4 currTransform = pTargetInstance->getTransform();
      const Matrix4& prevTransform = pTargetInstance->getPrevTransform();
      gpuCtx.spawnObjectToWorld = currTransform;
      gpuCtx.spawnPrevObjectToWorld = resolveSpawnPrevTransform(*pTargetInstance, currTransform, prevTransform, currentFrameId);

      gpuCtx.indices32bit = pTargetInstance->getBlas()->modifiedGeometryData.indexBuffer.indexType() == VK_INDEX_TYPE_UINT32 ? 1 : 0;
      gpuCtx.numTriangles = pTargetInstance->getBlas()->modifiedGeometryData.indexCount / 3;
      gpuCtx.spawnMeshIndexIdx = pTargetInstance->surface.indexBufferIndex;
      gpuCtx.spawnMeshPositionsIdx = pTargetInstance->surface.positionBufferIndex;
      gpuCtx.spawnMeshPrevPositionsIdx = pTargetInstance->surface.previousPositionBufferIndex;

      gpuCtx.spawnMeshColorsIdx = pTargetInstance->surface.color0BufferIndex;
      gpuCtx.spawnMeshTexcoordsIdx = pTargetInstance->surface.texcoordBufferIndex;
      gpuCtx.spawnMeshPositionsOffset = pTargetInstance->surface.positionOffset;
      gpuCtx.spawnMeshPrevPositionsOffset = pTargetInstance->surface.positionOffset + pTargetInstance->surface.previousPositionOffsetDelta;
      gpuCtx.spawnMeshPositionsStride = pTargetInstance->surface.positionStride;

      gpuCtx.spawnMeshColorsOffset = pTargetInstance->surface.color0Offset;
      gpuCtx.spawnMeshColorsStride = pTargetInstance->surface.color0Stride;
      gpuCtx.spawnMeshTexcoordsOffset = pTargetInstance->surface.texcoordOffset;
      gpuCtx.spawnMeshTexcoordsStride = pTargetInstance->surface.texcoordStride;
      if (spawnCtx.areaWeighted) {
        gpuCtx.areaDistributionOffset = kInvalidParticleAreaOffset;
        if (prepareSpawnArea(*pTargetInstance, gpuCtx, currentFrameId)) {
          const uint32_t blocks = particleAreaBlockCount(gpuCtx.numTriangles);
          for (uint32_t block = 0; block < blocks; ++block) {
            areaJobs.push_back({ contextIdx, block });
          }
          areaFinalizers.push_back({ contextIdx, 0u });
        }
      }
    }

    // Send data to GPU

    ctx->writeToBuffer(m_spawnContextsBuffer, 0, gpuSpawnContexts.size() * sizeof(GpuSpawnContext), gpuSpawnContexts.data());
    if (!areaJobs.empty()) {
      const uint32_t buildJobCount = uint32_t(areaJobs.size());
      areaJobs.insert(areaJobs.end(), areaFinalizers.begin(), areaFinalizers.end());
      buildSpawnAreas(ctx, areaJobs, buildJobCount);
    }

    for (const auto& keyPair : m_particleSystems) {
      const ParticleSystem& particleSystem = *(keyPair.second.get());
      if (particleSystem.spawnContextParticleMap.size() == 0) {
        assert(particleSystem.context.spawnParticleCount == 0);
        continue;
      }

      const std::vector<uint16_t>& particleSpawnMap = particleSystem.spawnContextParticleMap;
      ctx->writeToBuffer(particleSystem.getSpawnContextMappingBuffer(), 0, particleSpawnMap.size() * sizeof(uint16_t), particleSpawnMap.data());
    }
  }

  void RtxParticleSystemManager::submitDrawState(RtxContext* ctx) const {
    ScopedCpuProfileZone();
    if (!enable() || !m_initialized) {
      return;
    }

    for (const auto& keyPair : m_particleSystems) {
      const ParticleSystem& particleSystem = *(keyPair.second.get());

      // Here we create a fake draw call, and send it through the regular scene manager pipeline
      //   which has the advantage of supporting replacement materials.

      // This is a conservative estimate, so we must clamp particles to the known maximum
      const uint32_t numParticles = std::min(particleSystem.context.particleCount + particleSystem.context.spawnParticleCount, particleSystem.context.desc.maxNumParticles);
      if (numParticles == 0) {
        continue;
      }

      // This is used to uniquely hash particle system geometry data - we do this because the particle data is hashed differently from regular D3D9 geometry.
      const XXH64_hash_t particleHashConstant = XXH3_64bits_withSeed(&numParticles, sizeof(numParticles), particleSystem.getHash());

      const DxvkBufferSlice& vertexSlice = DxvkBufferSlice(particleSystem.getVertexBuffer());
      const DxvkBufferSlice& indexSlice = DxvkBufferSlice(particleSystem.getIndexBuffer());

      RasterGeometry particleGeometry;
      particleGeometry.indexBuffer = RasterBuffer(indexSlice, 0, sizeof(uint32_t), VK_INDEX_TYPE_UINT32);
      particleGeometry.indexCount = particleSystem.getIndicesPerParticle() * numParticles;
      particleGeometry.vertexCount = particleSystem.getVerticesPerParticle() * numParticles;
      particleGeometry.positionBuffer = RasterBuffer(vertexSlice, offsetof(ParticleVertex, position), sizeof(ParticleVertex), VK_FORMAT_R32G32B32_SFLOAT);
      particleGeometry.color0Buffer = RasterBuffer(vertexSlice, offsetof(ParticleVertex, color), sizeof(ParticleVertex), VK_FORMAT_B8G8R8A8_UNORM);
      particleGeometry.texcoordBuffer = RasterBuffer(vertexSlice, offsetof(ParticleVertex, texcoord), sizeof(ParticleVertex), VK_FORMAT_R32G32_SFLOAT);
      particleGeometry.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      particleGeometry.cullMode = VK_CULL_MODE_NONE;
      particleGeometry.frontFace = VK_FRONT_FACE_CLOCKWISE;
      particleGeometry.hashes[HashComponents::Indices] = particleHashConstant ^ particleSystem.getGeneration();
      particleGeometry.hashes[HashComponents::VertexPosition] = particleHashConstant ^ particleSystem.getGeneration();
      particleGeometry.hashes.precombine();

      const RtCamera& camera = ctx->getSceneManager().getCamera();

      DrawCallState newDrawCallState;
      newDrawCallState.modifyGeometryData() = particleGeometry; // Note: Geometry Data replaced
      newDrawCallState.modifyCategoryFlags() = particleSystem.categories;
      newDrawCallState.modifyCategoryFlags().set(InstanceCategories::Particle); // ?
      newDrawCallState.modifyCategoryFlags().clr(InstanceCategories::ParticleEmitter);
      newDrawCallState.modifyCategoryFlags().clr(InstanceCategories::Hidden);
      newDrawCallState.modifyTransformData().viewToProjection = camera.getViewToProjection();
      newDrawCallState.modifyTransformData().worldToView = camera.getWorldToView();
      newDrawCallState.modifyMaterialData() = particleSystem.legacyMaterialData;
      newDrawCallState.isExternalDraw = particleSystem.isExternalDraw;

      // We want to always have particles support vertex colour for now.
      newDrawCallState.modifyMaterialData().textureColorArg1Source = RtTextureArgSource::Texture;
      newDrawCallState.modifyMaterialData().textureColorArg2Source = RtTextureArgSource::VertexColor0;
      newDrawCallState.modifyMaterialData().textureColorOperation = DxvkRtTextureOperation::Modulate;
      newDrawCallState.modifyMaterialData().textureAlphaArg1Source = RtTextureArgSource::Texture;
      newDrawCallState.modifyMaterialData().textureAlphaArg2Source = RtTextureArgSource::VertexColor0;
      newDrawCallState.modifyMaterialData().textureAlphaOperation = DxvkRtTextureOperation::Modulate;
      newDrawCallState.modifyMaterialData().isVertexColorBakedLighting = false;

      ctx->getSceneManager().submitDrawState(ctx, newDrawCallState, &particleSystem.materialData);
    }
  }

  RtxParticleSystemManager::ParticleSystem::ParticleSystem(const RtxParticleSystemDesc& desc, const MaterialData& matData, const LegacyMaterialData& legacyMatData, const CategoryFlags& cats, const bool isExternal, const uint32_t seed) : context(desc)
    , materialData(matData)
    , legacyMaterialData(legacyMatData)
    , categories(cats)
    , isExternalDraw(isExternal)
    , lastSpawnTimeMs(GlobalTime::get().absoluteTimeMs()) {
    // Seed the RNG with a parameter from the manager, so we get unique random values for each particle system
    generator = std::default_random_engine(seed);
    // Store this hash since it cannot change now.
    // NOTE: This material data hash is stable within a run, but since hash depends on VK handles, it is not reliable across runs.
    // Seeded like the m_particleSystems key, so Remix API systems stay findable by this hash and game and API systems get distinct particle geometry hashes.
    m_cachedHash = XXH3_64bits_withSeed(&isExternalDraw, sizeof(isExternalDraw), materialData.getHash() ^ desc.calcHash());
    context.numVerticesPerParticle = getVerticesPerParticle();

    // Copy CPU-only animation data from RtxParticleSystemDesc
    animationData.minColor = desc.minColor;
    animationData.maxColor = desc.maxColor;
    animationData.minSize = desc.minSize;
    animationData.maxSize = desc.maxSize;
    animationData.maxVelocity = desc.maxVelocity;
    animationData.minRotationSpeed = desc.minRotationSpeed;
    animationData.maxRotationSpeed = desc.maxRotationSpeed;

    // classic square billboard
    static const float2 offsets[4] = {
        float2(-0.5f,  0.5f),
        float2(0.5f,  0.5f),
        float2(-0.5f, -0.5f),
        float2(0.5f, -0.5f)
    };

    // motion trail - first 4 are "head", last 4 are "tail"
    static const float2 offsetsMotionTrail[8] = {
      // TAIL quad (fixed)
      float2(-0.5f, -0.5f),
      float2(-0.5f,  0.0f),
      float2(0.5f, -0.5f),
      float2(0.5f,  0.0f),

      // HEAD quad (stretched)
      float2(-0.5f, 0.0f),
      float2(-0.5f, 0.5f),
      float2(0.5f, 0.0f),
      float2(0.5f, 0.5f)
    };

    if (desc.enableMotionTrail) {
      memcpy(&context.particleVertexOffsets[0], &offsetsMotionTrail[0], sizeof(offsetsMotionTrail));
    } else {
      memcpy(&context.particleVertexOffsets[0], &offsets[0], sizeof(offsets));
    }


  }

  void RtxParticleSystemManager::ParticleSystem::allocStaticBuffers(DxvkContext* ctx) {
    ScopedCpuProfileZone();

    if (m_count == nullptr) {
      m_count = new ConservativeCounter(ctx, 10, context.desc.maxNumParticles);
    }

    // Handle the reallocation of all GPU and CPU data structures.  

    const Rc<DxvkDevice>& device = ctx->getDevice();
    if (m_particles == nullptr || m_particles->info().size != sizeof(GpuParticle) * context.desc.maxNumParticles) {
      DxvkBufferCreateInfo info;
      info.size = sizeof(GpuParticle) * context.desc.maxNumParticles;
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT
        | VK_ACCESS_TRANSFER_READ_BIT
        | VK_ACCESS_SHADER_WRITE_BIT
        | VK_ACCESS_SHADER_READ_BIT;
      m_particles = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - State Buffer");

      ctx->clearBuffer(m_particles, 0, info.size, GpuParticle::kBufferClearValue);
    }

    if (m_vb == nullptr || m_vb->info().size != sizeof(ParticleVertex) * getMaxVertexCount()) {
      DxvkBufferCreateInfo info;
      info.size = sizeof(ParticleVertex) * getMaxVertexCount();
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT
        | VK_ACCESS_TRANSFER_READ_BIT
        | VK_ACCESS_SHADER_WRITE_BIT
        | VK_ACCESS_SHADER_READ_BIT;
      m_vb = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - Vertex Buffer");

      ctx->clearBuffer(m_vb, 0, info.size, 0);
    }

    if (m_ib == nullptr || m_ib->info().size != sizeof(uint32_t) * getMaxIndexCount()) {
      DxvkBufferCreateInfo info;
      info.size = sizeof(uint32_t) * getMaxIndexCount();
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
      m_ib = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - Index Buffer");

      std::vector<uint32_t> indices(getMaxIndexCount());
      for (int i = 0; i < context.desc.maxNumParticles; i++) {
        indices[i * getIndicesPerParticle() + 0] = i * getVerticesPerParticle() + 0;
        indices[i * getIndicesPerParticle() + 1] = i * getVerticesPerParticle() + 1;
        indices[i * getIndicesPerParticle() + 2] = i * getVerticesPerParticle() + 2;

        indices[i * getIndicesPerParticle() + 3] = i * getVerticesPerParticle() + 2;
        indices[i * getIndicesPerParticle() + 4] = i * getVerticesPerParticle() + 1;
        indices[i * getIndicesPerParticle() + 5] = i * getVerticesPerParticle() + 3;
      }

      if (context.desc.enableMotionTrail) {
        for (int i = 0; i < context.desc.maxNumParticles; i++) {
          indices[i * getIndicesPerParticle() + 6] = i * getVerticesPerParticle() + 1;
          indices[i * getIndicesPerParticle() + 7] = i * getVerticesPerParticle() + 4;
          indices[i * getIndicesPerParticle() + 8] = i * getVerticesPerParticle() + 3;

          indices[i * getIndicesPerParticle() + 9] = i * getVerticesPerParticle() + 3;
          indices[i * getIndicesPerParticle() + 10] = i * getVerticesPerParticle() + 4;
          indices[i * getIndicesPerParticle() + 11] = i * getVerticesPerParticle() + 6;

          indices[i * getIndicesPerParticle() + 12] = i * getVerticesPerParticle() + 4;
          indices[i * getIndicesPerParticle() + 13] = i * getVerticesPerParticle() + 5;
          indices[i * getIndicesPerParticle() + 14] = i * getVerticesPerParticle() + 6;

          indices[i * getIndicesPerParticle() + 15] = i * getVerticesPerParticle() + 6;
          indices[i * getIndicesPerParticle() + 16] = i * getVerticesPerParticle() + 5;
          indices[i * getIndicesPerParticle() + 17] = i * getVerticesPerParticle() + 7;
        }
      }

      ctx->writeToBuffer(m_ib, 0, info.size, indices.data());
    }

    if (m_spawnContextParticleMapBuffer == nullptr || m_spawnContextParticleMapBuffer->info().size != sizeof(uint16_t) * context.desc.maxNumParticles) {
      DxvkBufferCreateInfo info;
      info.size = sizeof(uint16_t) * context.desc.maxNumParticles;
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
      m_spawnContextParticleMapBuffer = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - Spawn Context Map Buffer");
      ctx->clearBuffer(m_spawnContextParticleMapBuffer, 0, info.size, 0);
    }

    if (!m_animationState.isValid()) {
      const uint32_t width = 256; // this parameter controls the resolution of the interpolation space for all system level parameters
      const uint32_t height = (uint32_t) ParticleAnimationDataRows::Count;
      auto ctxRc = Rc<DxvkContext>(ctx);
      m_animationState = device->getCommon()->getResources().createImageResource(ctxRc, "RTX Particles - Animation Data Tex", { width, height, 1 }, VK_FORMAT_R16G16B16A16_SFLOAT);

      // Helper to sample and interpolate from animation keyframes at normalized position u in [0,1]
      auto sampleAnimation = [](const auto& data, float u, auto defaultValue) {
        if (data.empty()) return decltype(data[0])(defaultValue);
        if (data.size() == 1) return data[0];
        const float pos = u * (data.size() - 1);
        const size_t idx0 = std::min((size_t) pos, data.size() - 1);
        const size_t idx1 = std::min(idx0 + 1, data.size() - 1);
        return lerp(data[idx0], data[idx1], pos - (float) idx0);
      };

      // Helper to write a vec4 to the animation texture
      auto writePixel = [](u16vec4& out, const vec4& val) {
        out.x = glm::packHalf1x16(val.x);
        out.y = glm::packHalf1x16(val.y);
        out.z = glm::packHalf1x16(val.z);
        out.w = glm::packHalf1x16(val.w);
      };

      std::vector<u16vec4> animData(width * height);
      for (uint32_t x = 0; x < width; ++x) {
        // Normalized particle life is 1 at birth and 0 at death, so reverse u for correct texture lookup
        const float u = 1.0f - float(x) / (width - 1u);

        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MinColor * width + x], sampleAnimation(animationData.minColor, u, vec4(1.0f)));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MaxColor * width + x], sampleAnimation(animationData.maxColor, u, vec4(1.0f)));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MinSize * width + x], vec4(sampleAnimation(animationData.minSize, u, vec2(1.0f, 1.0f)), 0, 0));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MaxSize * width + x], vec4(sampleAnimation(animationData.maxSize, u, vec2(1.0f, 1.0f)), 0, 0));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MinRotationSpeed * width + x], vec4(sampleAnimation(animationData.minRotationSpeed, u, 0.0f), 0, 0, 0));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MaxRotationSpeed * width + x], vec4(sampleAnimation(animationData.maxRotationSpeed, u, 0.0f), 0, 0, 0));
        writePixel(animData[(uint32_t) ParticleAnimationDataRows::MaxVelocity * width + x], vec4(sampleAnimation(animationData.maxVelocity, u, vec3(0.0f, 0.0f, 0.0f)), 0));
      }

      // Upload to the image
      VkImageSubresourceLayers subresources = {};
      subresources.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      subresources.mipLevel = 0;
      subresources.baseArrayLayer = 0;
      subresources.layerCount = 1;

      ctx->updateImage(m_animationState.image, subresources, { 0, 0, 0 }, { width, height, 1 }, animData.data(), width * sizeof(u16vec4), width * height * sizeof(u16vec4));
    }
  }

  void RtxParticleSystemManager::allocStaticBuffers(DxvkContext* ctx) {
    ScopedCpuProfileZone();

    const Rc<DxvkDevice>& device = ctx->getDevice();

    if (m_cb.ptr() == nullptr) {
      DxvkBufferCreateInfo info;
      info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT;
      info.size = sizeof(ParticleSystemConstants);
      m_cb = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - Constant Buffer");
    }

    if (m_spawnContextsBuffer == nullptr || m_spawnContextsBuffer->info().size < sizeof(GpuSpawnContext) * std::max(100u, (uint32_t) m_spawnContexts.size())) {
      DxvkBufferCreateInfo info;
      info.size = sizeof(GpuSpawnContext) * std::max(100u, (uint32_t) m_spawnContexts.size());
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
        | VK_BUFFER_USAGE_TRANSFER_DST_BIT
        | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
        | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
      info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
      info.access = VK_ACCESS_TRANSFER_WRITE_BIT
        | VK_ACCESS_TRANSFER_READ_BIT;
      m_spawnContextsBuffer = device->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::RTXBuffer, "RTX Particles - Spawn Context Buffer");
    }
  }

  void RtxParticleSystemManager::prepareForNextFrame() {
    // Spawn contexts dont persist across frames, this is because we want to support objects with unstable hashes.
    m_spawnContexts.clear();
    const uint32_t frame = device()->getCurrentFrameId();
    if ((frame & 31u) == 0 && !m_spawnAreaCache.empty()) {
      for (auto entry = m_spawnAreaCache.begin(); entry != m_spawnAreaCache.end();) {
        if (frame - entry->second.lastUsedFrame > 120) {
          releaseSpawnArea(entry->second.range);
          entry = m_spawnAreaCache.erase(entry);
        } else {
          ++entry;
        }
      }
      if (m_spawnAreaCache.empty()) {
        m_spawnAreas = nullptr;
        m_spawnAreaJobs = nullptr;
        m_spawnAreaBudgetWarning = false;
      }
    }

    // Signals which version of the vertex data we are on due to simulation

    // Update material systems including unregistering systems that have no particles remaining
    for (auto keyPairIt = m_particleSystems.begin(); keyPairIt != m_particleSystems.end();) {
      ParticleSystem& particleSystem = *keyPairIt->second.get();

      auto now = GlobalTime::get().absoluteTimeMs();
      const uint64_t maxTimeBetweenSpawnEventsMs = (uint64_t)((particleSystem.context.desc.spawnBurstDuration + particleSystem.context.desc.maxTimeToLive) * 1000);
      if ((particleSystem.lastSpawnTimeMs + maxTimeBetweenSpawnEventsMs) < now) {
        keyPairIt = m_particleSystems.erase(keyPairIt);
        continue;
      }

      ++particleSystem.generationIdx;

      particleSystem.context.spawnParticleOffset = particleSystem.context.particleHeadOffset;
      particleSystem.context.spawnParticleCount = 0;

      // Handle wrap around at a safe point (we have already ensured that spawning cant induce a wrap around early).
      if (particleSystem.context.particleHeadOffset >= particleSystem.context.desc.maxNumParticles) {
        particleSystem.context.particleHeadOffset = 0;
      }

      particleSystem.spawnContextParticleMap.clear();

      ++keyPairIt;
    }
  }

}
