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

#define RAB_HAS_CURRENT_GBUFFER 1
#define OPAQUE_MATERIAL_USE_POM 1
#define ENABLE_NRC 1

#include "rtx/pass/integrate/integrate_nee_binding_indices.h"

#include "rtx/pass/common_bindings.slangh"
#include "rtx/pass/integrate/integrate_nee_bindings.slangh"
#include "rtx/pass/sparse_rendering/sparse_rendering.slangh"
#include "rtx/pass/sparse_rendering/compact_active_pixels.slangh"
#include "rtx/utility/gbuffer_helpers.slangh"
#include "rtx/utility/debug_view_helpers.slangh"
#include "rtx/algorithm/integrator_helpers.slangh"
#include "rtx/algorithm/nee_cache.h"
#include "rtx/algorithm/integrator.slangh"
#include "rtx/pass/nrc/nrc_utilities.slangh"
#include "rtx/pass/nrc/nrc_optical_receiver.slangh"
#include "rtx/pass/nrc/nrc_debug_view_utilities.slangh"
#include "rtx/pass/integrate/receiver_emissive_nee.slangh"

void addRadianceToNrcTrainingPathVertex(
  uvec2 trainingPixelCoordinate,
  uint bounceIndex,
  vec3 radiance)
{
  const uint trainingPathVertexIndex = NrcCalculateTrainingPathVertexIndex(
    cb.nrcArgs.nrcConstants.trainingDimensions,
    trainingPixelCoordinate,
    bounceIndex, 
    cb.nrcArgs.nrcConstants.maxPathVertices);

  // Sanitize the inputs since they occasionally have NaNs
  f16vec3 dummyThroughput = f16vec3(1); 
  Nrc::sanitizeNrcInputs(true, cb.nrcArgs, dummyThroughput, radiance);

  // Combine with previous radiance
  NrcPackedPathVertex nrcPackedPathVertex = TrainingPathVertices[trainingPathVertexIndex];
  nrcPackedPathVertex.data[0] = NrcEncodeLogLuvHdr(radiance + NrcDecodeLogLuvHdr(nrcPackedPathVertex.data[0]));
  
  // Write the combined radiance out
  TrainingPathVertices[trainingPathVertexIndex] = nrcPackedPathVertex;
  
  // Register radiance for a training path
  Nrc::debugRegisterNrcRadiance(trainingPixelCoordinate, true, bounceIndex, radiance, dummyThroughput, cb.debugView);
}

#if (INTEGRATE_NEE_THREADS_DISPATCH_WIDTH * INTEGRATE_NEE_THREADS_DISPATCH_HEIGHT) != COMPACT_ACTIVE_PIXELS_CONSUMER_GROUP_SIZE
#error "A compacted launch needs COMPACT_ACTIVE_PIXELS_CONSUMER_GROUP_SIZE threads per group."
#endif

[shader("compute")]
[numthreads(INTEGRATE_NEE_THREADS_DISPATCH_WIDTH, INTEGRATE_NEE_THREADS_DISPATCH_HEIGHT, 1)]
void main(uint2 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
  uint2 threadIndex;
  uvec2 compactedCoordinate;
  if (!loadCompactedCoordinate(dispatchThreadId, groupId.x, groupIndex, ActivePixelCount,
                              cb.camera.resolution, cb.sparseRenderingArgs, threadIndex, compactedCoordinate))
  {
    return;
  }

  const bool gBufferMiss = isGBufferMiss(compactedCoordinate, PrimaryConeRadius);

  // Early out if the primary surface was a miss or if the indirect integrator was not selected
  // to output indirect lighting information
  if (gBufferMiss)
  {
    // Make sure to clear out pixels we're skipping over since NRC resolve pass reads from all the output pixels after this pass
    PrimaryIndirectDiffuseLobeRadianceHitDistance[compactedCoordinate] = vec4(vec3(0), kEmptyPixelHitDistance);
    PrimaryIndirectSpecularLobeRadianceHitDistance[compactedCoordinate] = vec4(vec3(0), kEmptyPixelHitDistance);

    return;
  }

  const GeometryFlags geometryFlags = geometryFlagsReadFromGBuffer(compactedCoordinate, SharedFlags);

  vec4 indirectDiffuseOutput = vec4(0);
  vec4 indirectSpecularOutput = vec4(0);
  if (geometryFlags.primarySelectedIntegrationSurface)
  {
    const vec4 indirectRadianceHitDistance = IndirectRadianceHitDistance[compactedCoordinate];
    if (!geometryFlags.firstSampledLobeUsesDiffuseSignal)
    {
      indirectSpecularOutput = indirectRadianceHitDistance;
      indirectSpecularOutput.xyz = clamp(indirectSpecularOutput.xyz, 0, cb.primaryIndirectSpecularFireflyFilteringThreshold);
    }
    else
    {
      indirectDiffuseOutput = indirectRadianceHitDistance;
    }
  }

  // The primary-only NEE resolve cannot contribute to an indirect path selected on the secondary endpoint.
  if (!cb.neeCacheArgs.enable || !geometryFlags.primarySelectedIntegrationSurface)
  {
    PrimaryIndirectDiffuseLobeRadianceHitDistance[compactedCoordinate] = indirectDiffuseOutput;
    PrimaryIndirectSpecularLobeRadianceHitDistance[compactedCoordinate] = indirectSpecularOutput;
    return;
  }

  // Everything above is addressed by the compacted coordinate, so the pixel coordinate is deferred past both early-outs.
  const uvec2 pixelCoordinate = loadLaunchPixelCoordinate(threadIndex, ActivePixelCoords, cb.sparseRenderingArgs);

  // Indirect optical queries get emissive NEE in the direct pass. A full-radiance
  // query only needs this explicit sample when the receiver supplies a training path.
  const bool cachedPrimary = cb.nrcArgs.opticalQueryLimit != 0 && geometryFlags.pairedOpticalDirect &&
    opticalReceiverCached(OpticalReceiverData[compactedCoordinate].w, true);
  uint2 nrcTrainingPixelCoordinate;
  const bool hasNrcTrainingPath = cb.enableNrc && cb.allowNrcTraining &&
    Nrc::calculateNrcTrainingPathForQueryPixel(pixelCoordinate, cb.sparseRenderingArgs.resampledNrcTrainingPaths,
      NrcTrainingQueryReservoir, cb.nrcArgs, nrcTrainingPixelCoordinate);
  if (cachedPrimary && (!cb.nrcArgs.nrcConstants.radianceCacheDirect || !hasNrcTrainingPath))
  {
    PrimaryIndirectDiffuseLobeRadianceHitDistance[compactedCoordinate] = indirectDiffuseOutput;
    PrimaryIndirectSpecularLobeRadianceHitDistance[compactedCoordinate] = indirectSpecularOutput;
    return;
  }

  // Note: Re-derive the original primary ray direction.
  const Ray originalPrimaryRay = rayCreatePrimaryFromPixel(cb.camera, pixelCoordinate);

  // Deserialize the Ray
  GBufferMemoryMinimalRay gBufferMemoryMinimalRay;
  gBufferMemoryMinimalRay.spreadAngle = float16_t(cb.screenSpacePixelSpreadHalfAngle);
  const MinimalRay minimalRay = minimalRayCreate(gBufferMemoryMinimalRay);
  Ray primaryRay;
  primaryRay.spreadAngle = minimalRay.spreadAngle;

  // Deserialize the Ray Interaction
  MinimalRayInteraction minimalRayInteraction = minimalRayInteractionReadFromGBuffer(
    originalPrimaryRay, compactedCoordinate, PrimaryViewDirection, PrimaryConeRadius);

  // Deserialize the Surface Interaction
  MinimalSurfaceInteraction minimalSurfaceInteraction = minimalSurfaceInteractionReadFromGBufferWithError(
    compactedCoordinate, PrimaryWorldPositionWorldTriangleNormal, PrimaryPositionError);

  // Deserialize the Surface Material Interaction
  PolymorphicSurfaceMaterialInteraction polymorphicSurfaceMaterialInteraction = polymorphicSurfaceMaterialInteractionReadFromGBuffer(
    pixelCoordinate, compactedCoordinate, pixelCoordinate,
    PrimaryWorldShadingNormal, PrimaryPerceptualRoughness, PrimaryAlbedo, PrimaryBaseReflectivity,
    SharedMaterialData0, SharedMaterialData1, SharedSurfaceIndex, SharedSubsurfaceData, SharedSubsurfaceDiffusionProfileData);

  if (cb.neeCacheArgs.enableOnFirstBounce &&
      polymorphicSurfaceMaterialInteractionGetTypeHelper(polymorphicSurfaceMaterialInteraction) == surfaceMaterialTypeOpaque)
  {
    const OpaqueSurfaceMaterialInteraction receiver = opaqueSurfaceMaterialInteractionCreate(polymorphicSurfaceMaterialInteraction);
    vec3 diffuseLight;
    vec3 specularLight;
    evaluateReceiverEmissiveNee(pixelCoordinate, geometryFlags, primaryRay,
      minimalRayInteraction, minimalSurfaceInteraction,
      receiver,
      SharedSurfaceIndex[compactedCoordinate], asfloat(SharedTextureCoord[compactedCoordinate]),
      hasNrcTrainingPath, diffuseLight, specularLight);

    if (!cachedPrimary)
    {
      PrimaryBaseReflectivity[compactedCoordinate] = vec4(opaqueSurfaceMaterialGetAdjustedBaseReflectivity(receiver), 0.0f);
    }

    // This pass only visits the selected primary. Undo its selection for the
    // camera even when paired direct lighting is unavailable. Training is local.
    const float cameraWeight = rcp(SharedIntegrationSurfacePdf[compactedCoordinate]);
    indirectDiffuseOutput.xyz += diffuseLight * cameraWeight;
    indirectSpecularOutput.xyz += specularLight * cameraWeight;

    if (hasNrcTrainingPath && any(diffuseLight + specularLight > 0))
    {
      addRadianceToNrcTrainingPathVertex(nrcTrainingPixelCoordinate, 0u, diffuseLight + specularLight);
    }
  }

  PrimaryIndirectDiffuseLobeRadianceHitDistance[compactedCoordinate] = indirectDiffuseOutput;
  PrimaryIndirectSpecularLobeRadianceHitDistance[compactedCoordinate] = indirectSpecularOutput;
}
