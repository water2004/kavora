/*
* Copyright (c) 2023-2026, NVIDIA CORPORATION. All rights reserved.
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
#include "rtx_pathtracer_integrate_direct.h"
#include "dxvk_device.h"
#include "rtx_shader_manager.h"

#include "rtx/pass/common_binding_indices.h"
#include "rtx/pass/integrate/integrate_direct_binding_indices.h"

#include <rtx_shaders/integrate_direct_rayquery_raygen.h>

#include "dxvk_scoped_annotation.h"
#include "rtx_context.h"
#include "rtx_global_volumetrics.h"
#include "rtx_options.h"
#include "rtx_sparse_rendering.h"
#include "rtx_neural_radiance_cache.h"
#include "rtx_opacity_micromap_manager.h"

namespace dxvk {

  // Defined within an unnamed namespace to ensure unique definition across binary
  namespace {
    class IntegrateDirectRayGenShader : public ManagedShader {
    public:
      BINDLESS_ENABLED()

      BEGIN_PARAMETER()
        COMMON_RAYTRACING_BINDINGS

        SAMPLERCUBE(INTEGRATE_DIRECT_BINDING_SKYPROBE)
        SAMPLER(INTEGRATE_DIRECT_BINDING_LINEAR_WRAP_SAMPLER)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SKY_CDF)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SKY_SAMPLES)

        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_INTEGRATION_SURFACE_PDF_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_MATERIAL_DATA0_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_MATERIAL_DATA1_INPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_OPTICAL_RECEIVER_DATA)
        RW_STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_NRC_QUERY_PARAMS)
        RW_STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_NRC_COUNTERS)
        RW_STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_OPTICAL_DEMAND)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_NRC_TRAINING_QUERY_RESERVOIR)
        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_PRIMITIVE_ID_PREFIX_SUM)
        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_OPTICAL_DIRECT_COORDINATES_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_TEXTURE_COORD_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_SURFACE_INDEX_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_SUBSURFACE_DATA_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_SUBSURFACE_DIFFUSION_PROFILE_DATA_INPUT)
        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_ACTIVE_PIXEL_COORDS_INPUT)
        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_ACTIVE_PIXEL_COUNT_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_COMPACTED_PIXEL_INDICES)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_TILE_ACTIVE_COUNTS)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_LINEAR_VIEW_Z)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_OPTICAL_EMISSIVE_DIFFUSE)

        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_WORLD_SHADING_NORMAL_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_PERCEPTUAL_ROUGHNESS_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_ALBEDO_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_VIEW_DIRECTION_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_CONE_RADIUS_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_WORLD_POSITION_WORLD_TRIANGLE_NORMAL_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_POSITION_ERROR_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_SHADOW_TERMINATOR_FIX_INPUT)
        RW_STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_PRIMARY_RTXDI_RESERVOIR)

        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_WORLD_SHADING_NORMAL_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_PERCEPTUAL_ROUGHNESS_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_ALBEDO_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_VIEW_DIRECTION_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_CONE_RADIUS_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_WORLD_POSITION_WORLD_TRIANGLE_NORMAL_INPUT)
        TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_POSITION_ERROR_INPUT)

        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_FLAGS_INPUT_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SHARED_MEDIUM_STATE_INPUT_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_BASE_REFLECTIVITY_INPUT_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_BASE_REFLECTIVITY_INPUT_OUTPUT)

        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_DIRECT_DIFFUSE_LOBE_RADIANCE_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_DIRECT_SPECULAR_LOBE_RADIANCE_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_COMBINED_DIFFUSE_LOBE_RADIANCE_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_SECONDARY_COMBINED_SPECULAR_LOBE_RADIANCE_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_PRIMARY_RTXDI_ILLUMINANCE_OUTPUT)

        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_NEE_CACHE)
        STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_NEE_CACHE_SAMPLE)
        RW_STRUCTURED_BUFFER(INTEGRATE_DIRECT_BINDING_NEE_CACHE_TASK)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_NEE_CACHE_THREAD_TASK)

        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_INDIRECT_RAY_ORIGIN_DIRECTION_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_INDIRECT_THROUGHPUT_CONE_RADIUS_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_INDIRECT_FIRST_HIT_PERCEPTUAL_ROUGHNESS_OUTPUT)
        RW_TEXTURE2D(INTEGRATE_DIRECT_BINDING_INDIRECT_FIRST_SAMPLED_LOBE_DATA_OUTPUT)
      END_PARAMETER()
    };
  }

  DxvkPathtracerIntegrateDirect::DxvkPathtracerIntegrateDirect(DxvkDevice* device) : CommonDeviceObject(device) {
  }

  void DxvkPathtracerIntegrateDirect::prewarmShaders(DxvkPipelineManager& pipelineManager) const {
    ScopedCpuProfileZoneN("Direct Integrate Shader Prewarming");

    const bool isOpacityMicromapSupported = OpacityMicromapManager::checkIsOpacityMicromapSupported(*m_device);

    if (RtxOptions::Shader::prewarmAllVariants()) {
      for (int32_t ommEnabled = isOpacityMicromapSupported; ommEnabled >= 0; ommEnabled--) {
        pipelineManager.registerRaytracingShaders(getPipelineShaders(ommEnabled));
      }
    } else {
      // Note: The getter for OMM enabled also checks if OMMs are supported, so we do not need to check for that manually.
      const bool ommEnabled = RtxOptions::getEnableOpacityMicromap();

      pipelineManager.registerRaytracingShaders(getPipelineShaders(ommEnabled));
    }
  }

  void DxvkPathtracerIntegrateDirect::dispatch(
    RtxContext* ctx, 
    DirectIntegrationResources resources) {
    ScopedGpuProfileZone(ctx, "Integrate Direct Raytracing");
    ctx->setFramePassStage(RtxFramePassStage::DirectIntegration);

    // Count competing finite pairs, ping-ponging the previous demand on the GPU.
    const auto& args = resources.get<&RaytracingFrame::m_raytraceArgs>();
    if (args.nrcArgs.opticalQueryLimit != 0) {
      if (m_opticalDemand == nullptr) {
        DxvkBufferCreateInfo info = {};
        info.size = 2 * sizeof(uint32_t);
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;
        info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        m_opticalDemand = ctx->getDevice()->createBuffer(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
          DxvkMemoryStats::Category::RTXBuffer, "Optical receiver query demand");
        ctx->clearBuffer(m_opticalDemand, 0, info.size, 0);
      } else {
        ctx->clearBuffer(m_opticalDemand, (args.frameIdx & 1u) * sizeof(uint32_t), sizeof(uint32_t), 0);
      }
    } else {
      m_opticalDemand = nullptr;
    }

    ctx->bindCommonRayTracingResources();
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_OPTICAL_DEMAND, optionalBufferSlice(m_opticalDemand));

    Rc<DxvkSampler> linearSampler = ctx->getResourceManager().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SKYPROBE, ctx->getResourceManager().getSkyProbe(ctx).view, nullptr);
    const auto& sky = ctx->getDevice()->getCommon()->metaGlobalVolumetrics();
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SKY_CDF, sky.getSkyLuminanceCdf(), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SKY_SAMPLES, sky.getSkySamples(), nullptr);
    ctx->bindResourceSampler(INTEGRATE_DIRECT_BINDING_SKYPROBE, linearSampler);
    ctx->bindResourceSampler(INTEGRATE_DIRECT_BINDING_LINEAR_WRAP_SAMPLER,
      ctx->getResourceManager().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
        VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));

    // Inputs 

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_INTEGRATION_SURFACE_PDF_INPUT, resources.get<&RaytracingFrame::m_sharedIntegrationSurfacePdf>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_SHADOW_TERMINATOR_FIX_INPUT, resources.get<&RaytracingFrame::getCurrentSharedTerminatorFix>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_MATERIAL_DATA0_INPUT, resources.get<&RaytracingFrame::m_sharedMaterialData0>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_MATERIAL_DATA1_INPUT, resources.get<&RaytracingFrame::m_sharedMaterialData1>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_OPTICAL_RECEIVER_DATA, resources.get<&RaytracingFrame::m_opticalDirectMaterial>().view, nullptr);
    auto& nrc = ctx->getCommonObjects()->metaNeuralRadianceCache();
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_NRC_QUERY_PARAMS,
      nrc.getBufferSlice(*ctx, NeuralRadianceCache::ResourceType::QueryRadianceParams));
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_NRC_COUNTERS,
      nrc.getBufferSlice(*ctx, NeuralRadianceCache::ResourceType::Counters));
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_NRC_TRAINING_QUERY_RESERVOIR, nrc.getTrainingQueryReservoir().view, nullptr);
    Rc<DxvkBuffer> primitiveIDPrefixSumBuffer = ctx->getSceneManager().getCurrentFramePrimitiveIDPrefixSumBuffer();
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_PRIMITIVE_ID_PREFIX_SUM, optionalBufferSlice(primitiveIDPrefixSumBuffer));
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_OPTICAL_DIRECT_COORDINATES_INPUT, optionalBufferSlice(resources.get<&RaytracingFrame::m_opticalDirectCoordinates>()));
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_TEXTURE_COORD_INPUT, resources.get<&RaytracingFrame::m_sharedTextureCoord>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_SURFACE_INDEX_INPUT, resources.get<&RaytracingFrame::m_sharedSurfaceIndex>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_SUBSURFACE_DATA_INPUT, resources.get<&RaytracingFrame::m_sharedSubsurfaceData>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_SUBSURFACE_DIFFUSION_PROFILE_DATA_INPUT, resources.get<&RaytracingFrame::m_sharedSubsurfaceDiffusionProfileData>().view, nullptr);
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_ACTIVE_PIXEL_COORDS_INPUT, optionalBufferSlice(resources.get<&RaytracingFrame::m_sparseRenderingActivePixelCoords>()));
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_ACTIVE_PIXEL_COUNT_INPUT, optionalBufferSlice(resources.get<&RaytracingFrame::m_sparseRenderingActivePixelCount>()));
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_COMPACTED_PIXEL_INDICES, resources.get<&RaytracingFrame::m_sparseRenderingCompactedPixelIndices>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_TILE_ACTIVE_COUNTS, resources.get<&RaytracingFrame::m_sparseRenderingTileActiveCounts>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_LINEAR_VIEW_Z, resources.get<&RaytracingFrame::m_secondaryLinearViewZ>().view, nullptr);
    // RR leaves this dense NRD guide available between the last PSR seed read and alpha composition.
    const bool reuseLighting = resources.get<&RaytracingFrame::m_raytraceArgs>().nrcArgs.reuseOpticalLighting;
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_OPTICAL_EMISSIVE_DIFFUSE,
      reuseLighting ? resources.get<&RaytracingFrame::m_secondaryVirtualMotionVector>().view(Resources::AccessType::Write) : nullptr, nullptr);

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_WORLD_SHADING_NORMAL_INPUT, resources.get<&RaytracingFrame::m_primaryWorldShadingNormal>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_PERCEPTUAL_ROUGHNESS_INPUT, resources.get<&RaytracingFrame::m_primaryPerceptualRoughness>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_ALBEDO_INPUT, resources.get<&RaytracingFrame::m_primaryAlbedo>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_VIEW_DIRECTION_INPUT, resources.get<&RaytracingFrame::m_primaryViewDirection>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_CONE_RADIUS_INPUT, resources.get<&RaytracingFrame::m_primaryConeRadius>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_WORLD_POSITION_WORLD_TRIANGLE_NORMAL_INPUT, resources.get<&RaytracingFrame::getCompactedPrimaryWorldPositionWorldTriangleNormal>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_POSITION_ERROR_INPUT, resources.get<&RaytracingFrame::m_primaryPositionError>().view, nullptr);
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_PRIMARY_RTXDI_RESERVOIR, resources.get<&RaytracingFrame::m_rtxdiReservoirBuffer>().slice(Resources::AccessType::ReadWrite, RtxOptions::useRTXDI()));

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_WORLD_SHADING_NORMAL_INPUT, resources.get<&RaytracingFrame::m_secondaryWorldShadingNormal>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_PERCEPTUAL_ROUGHNESS_INPUT, resources.get<&RaytracingFrame::m_secondaryPerceptualRoughness>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_ALBEDO_INPUT, resources.get<&RaytracingFrame::m_secondaryAlbedo>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_VIEW_DIRECTION_INPUT, resources.get<&RaytracingFrame::m_secondaryViewDirection>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_CONE_RADIUS_INPUT, resources.get<&RaytracingFrame::m_secondaryConeRadius>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_WORLD_POSITION_WORLD_TRIANGLE_NORMAL_INPUT, resources.get<&RaytracingFrame::m_secondaryWorldPositionWorldTriangleNormal>().view(Resources::AccessType::Read), nullptr);

    // Inputs / Outputs

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_FLAGS_INPUT_OUTPUT, resources.get<&RaytracingFrame::m_sharedFlags>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SHARED_MEDIUM_STATE_INPUT_OUTPUT, resources.get<&RaytracingFrame::m_sharedMediumState>().view, nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_BASE_REFLECTIVITY_INPUT_OUTPUT, resources.get<&RaytracingFrame::m_primaryBaseReflectivity>().view(Resources::AccessType::ReadWrite), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_BASE_REFLECTIVITY_INPUT_OUTPUT, resources.get<&RaytracingFrame::m_secondaryBaseReflectivity>().view(Resources::AccessType::ReadWrite), nullptr);

    // Outputs

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_DIRECT_DIFFUSE_LOBE_RADIANCE_OUTPUT, resources.get<&RaytracingFrame::m_primaryDirectDiffuseRadiance>().view(Resources::AccessType::Write), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_DIRECT_SPECULAR_LOBE_RADIANCE_OUTPUT, resources.get<&RaytracingFrame::m_primaryDirectSpecularRadiance>().view(Resources::AccessType::Write), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_COMBINED_DIFFUSE_LOBE_RADIANCE_OUTPUT, resources.get<&RaytracingFrame::m_secondaryCombinedDiffuseRadiance>().view(Resources::AccessType::Write), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_COMBINED_SPECULAR_LOBE_RADIANCE_OUTPUT, resources.get<&RaytracingFrame::m_secondaryCombinedSpecularRadiance>().view(Resources::AccessType::Write), nullptr);
    const bool rtxdiIlluminanceAllocated = ctx->getResourceManager().areRtxdiIlluminanceResourcesAllocated();
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_PRIMARY_RTXDI_ILLUMINANCE_OUTPUT,
      rtxdiIlluminanceAllocated
      ? resources.get<&RaytracingFrame::getCurrentRtxdiIlluminance>().view(Resources::AccessType::Write)
      : nullptr, nullptr);
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_NEE_CACHE, DxvkBufferSlice(resources.get<&RaytracingFrame::m_neeCache>(), 0, resources.get<&RaytracingFrame::m_neeCache>()->info().size));
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_NEE_CACHE_SAMPLE, DxvkBufferSlice(resources.get<&RaytracingFrame::m_neeCacheSample>(), 0, resources.get<&RaytracingFrame::m_neeCacheSample>()->info().size));
    ctx->bindResourceBuffer(INTEGRATE_DIRECT_BINDING_NEE_CACHE_TASK, DxvkBufferSlice(resources.get<&RaytracingFrame::m_neeCacheTask>(), 0, resources.get<&RaytracingFrame::m_neeCacheTask>()->info().size));
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_NEE_CACHE_THREAD_TASK, resources.get<&RaytracingFrame::m_neeCacheThreadTask>().view, nullptr);

    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_INDIRECT_RAY_ORIGIN_DIRECTION_OUTPUT, resources.get<&RaytracingFrame::m_indirectRayOriginDirection>().view(Resources::AccessType::Write), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_INDIRECT_THROUGHPUT_CONE_RADIUS_OUTPUT, resources.get<&RaytracingFrame::m_indirectThroughputConeRadius>().view(Resources::AccessType::Write), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_INDIRECT_FIRST_HIT_PERCEPTUAL_ROUGHNESS_OUTPUT, resources.get<&RaytracingFrame::m_indirectFirstHitPerceptualRoughness>().view(Resources::AccessType::Write), nullptr);

    // Aliased resources
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_SECONDARY_POSITION_ERROR_INPUT, resources.get<&RaytracingFrame::m_secondaryPositionError>().view(Resources::AccessType::Read), nullptr);
    ctx->bindResourceView(INTEGRATE_DIRECT_BINDING_INDIRECT_FIRST_SAMPLED_LOBE_DATA_OUTPUT, resources.get<&RaytracingFrame::m_indirectFirstSampledLobeData>().view(Resources::AccessType::Write), nullptr);

    const VkExtent3D& rayDims = resources.get<&RaytracingFrame::m_compositeOutputExtent>();

    const bool ommEnabled = RtxOptions::getEnableOpacityMicromap();

    // Under sparse rendering the launch covers the global active-pixel list instead of the screen grid.
    const bool compactedLaunch = resources.get<&RaytracingFrame::m_raytraceArgs>().sparseRenderingArgs.mode != SparseRenderingMode::Off;

    ctx->bindRaytracingPipelineShaders(getPipelineShaders(ommEnabled));
    if (compactedLaunch) {
      ctx->traceRaysIndirect(resources.get<&RaytracingFrame::m_sparseRenderingTraceRaysIndirectArgs>(), 0);
    } else {
      ctx->traceRays(rayDims.width, rayDims.height, rayDims.depth);
    }
  }

  DxvkRaytracingPipelineShaders DxvkPathtracerIntegrateDirect::getPipelineShaders(
    const bool ommEnabled) {

    DxvkRaytracingPipelineShaders shaders;
    shaders.debugName = "Integrate Direct RayQuery (RGS)";
    shaders.addGeneralShader(GET_SHADER_VARIANT(VK_SHADER_STAGE_RAYGEN_BIT_KHR, IntegrateDirectRayGenShader, integrate_direct_rayquery_raygen));

    if (ommEnabled) {
      shaders.pipelineFlags |= VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT;
    }

    return shaders;
  }

}
