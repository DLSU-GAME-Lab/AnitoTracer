#include "SceneTLAS.hpp"
#include "../../RenderData.hpp"
#include "Models/ModelManager.hpp"
#include <algorithm>
#include <string>
#include <vector>

namespace Diligent {

    namespace {
        // One record per geometry of the model's BLAS, in the BLAS's order, with the instance's overrides applied
        // the same way BasePipeline::RenderModelWithSRB applies them when the model is drawn
        void AppendGeometryRecords(const ModelRenderInstance& instance, bool transmissionIsGlass, std::vector<SceneGeometryRecord>& records)
        {
            const Model& model = *instance.ModelData;
            const SceneGeometryPool& pool = ModelManager::GetInstance().GetSceneGeometryPool();
            const bool inPool = model.PoolVertexBase != SceneGeometryPool::kNotInPool && model.PoolIndexBase != SceneGeometryPool::kNotInPool;

            for (Uint32 submeshIdx : model.BLASSubmeshes) {
                const SubMesh& submesh = model.SubMeshes[submeshIdx];

                SceneGeometryRecord record;
                if (inPool) {
                    record.FirstIndex = model.PoolIndexBase + submesh.IndexOffset;
                    record.BaseVertex = model.PoolVertexBase;
                    record.Flags |= SCENE_GEOMETRY_IN_POOL;
                }

                // The object's overrides, with this submesh's laid over them where its node in the hierarchy has some
                const MaterialOverrides& over = instance.OverridesFor(submeshIdx);

                if (submesh.MaterialIndex < model.PBRMaterials.size()) {
                    const PBRMaterial& mat = model.PBRMaterials[submesh.MaterialIndex];

                    record.BaseColor = glm::vec4(mat.BaseColorFactor.r, mat.BaseColorFactor.g, mat.BaseColorFactor.b, mat.BaseColorFactor.a);
                    record.Roughness = over.OverrideRoughness ? over.Roughness : mat.RoughnessFactor;
                    record.Metallic = over.OverrideMetallic ? over.Metallic : mat.MetallicFactor;
                    if (over.OverrideRoughness) record.Flags |= SCENE_GEOMETRY_ROUGHNESS_FIXED;
                    if (over.OverrideMetallic) record.Flags |= SCENE_GEOMETRY_METALLIC_FIXED;

                    const glm::vec3 materialEmissive = glm::vec3(mat.EmissiveFactor.r, mat.EmissiveFactor.g, mat.EmissiveFactor.b) * mat.EmissiveStrength;
                    record.Emissive = over.OverrideEmissive ? over.Emissive : materialEmissive;
                    record.EmissiveLight = over.OverrideEmissiveLight ? over.EmissiveLight : 1.0f;

                    record.BaseColorTexture = pool.GetTextureSlot(mat.BaseColor);
                    record.MetallicRoughnessTexture = pool.GetTextureSlot(mat.MetallicRoughness);
                    record.EmissiveTexture = pool.GetTextureSlot(mat.Emissive);

                    const float transmission = instance.ResolveLayers(mat, submeshIdx).Transmission;
                    if (mat.AlphaMode == MaterialAlphaMode::Blend) {
                        record.Flags |= SCENE_GEOMETRY_BLEND;
                        // Glass that also lets light through takes what its alpha says away from what the transmission lets pass
                        if (transmission > 0.0f) record.Transmission = transmission;
                    }
                    else if (transmissionIsGlass && transmission > 0.0f) {
                        // Opaque, but light goes through it: glass of the base color, whose alpha means nothing here
                        record.Flags |= SCENE_GEOMETRY_BLEND | SCENE_GEOMETRY_TRANSMISSIVE;
                        record.Transmission = transmission;
                    }
                    else if (mat.AlphaMode == MaterialAlphaMode::Mask) {
                        record.Flags |= SCENE_GEOMETRY_ALPHA_MASK;
                        record.AlphaCutoff = mat.AlphaCutoff;
                    }
                }

                // Glass whatever the material says: rays see it with the override's alpha
                if (over.OverrideAlpha) {
                    record.BaseColor.a = over.Alpha;
                    record.Flags = (record.Flags & ~static_cast<uint32_t>(SCENE_GEOMETRY_ALPHA_MASK)) | SCENE_GEOMETRY_BLEND;
                    record.AlphaCutoff = 0.0f;
                }

                records.push_back(record);
            }
        }
    }

    void SceneTLAS::Initialize(IRenderDevice* pDevice, Uint32 maxInstances, bool geometryRecords)
    {
        m_pDevice = pDevice;

        m_WriteGeometryRecords = geometryRecords && ModelManager::GetInstance().GetSceneGeometryPool().IsEnabled();
        if (m_WriteGeometryRecords && !m_GeometryRecords.IsInitialized()) {
            m_GeometryRecords.Initialize(pDevice, "Scene Geometry Records", sizeof(SceneGeometryRecord), 256);
        }

        TopLevelASDesc TLASDesc;
        TLASDesc.Name = "Scene TLAS";
        TLASDesc.MaxInstanceCount = maxInstances;
        TLASDesc.Flags = RAYTRACING_BUILD_AS_PREFER_FAST_TRACE | RAYTRACING_BUILD_AS_ALLOW_UPDATE;

        m_pTLAS.Release();
        m_Built = false;
        pDevice->CreateTLAS(TLASDesc, &m_pTLAS);
        if (!m_pTLAS) return;

        BufferDesc ScratchBuffDesc;
        ScratchBuffDesc.Name = "TLAS Build Scratch Buffer";
        ScratchBuffDesc.Size = m_pTLAS->GetScratchBufferSizes().Build;
        ScratchBuffDesc.Usage = USAGE_DEFAULT;
        ScratchBuffDesc.BindFlags = BIND_RAY_TRACING;

        m_pScratchBuffer.Release();
        pDevice->CreateBuffer(ScratchBuffDesc, nullptr, &m_pScratchBuffer);
    }

    void SceneTLAS::EnsureInstanceBufferSize(Uint64 requiredSize)
    {
        if (m_pInstanceBuffer && m_pInstanceBuffer->GetDesc().Size >= requiredSize) return;

        BufferDesc InstBuffDesc;
        InstBuffDesc.Name = "TLAS Instance Buffer";
        InstBuffDesc.Size = requiredSize * 2; // Headroom so a growing scene doesn't reallocate every frame
        InstBuffDesc.Usage = USAGE_DEFAULT;
        InstBuffDesc.BindFlags = BIND_RAY_TRACING;
        InstBuffDesc.CPUAccessFlags = CPU_ACCESS_NONE;

        m_pInstanceBuffer.Release();
        m_pDevice->CreateBuffer(InstBuffDesc, nullptr, &m_pInstanceBuffer);
    }

    namespace {
        // Nothing of it is drawn, so rays don't see it either
        bool IsEmpty(const ModelRenderInstance& instance)
        {
            return instance.OpaqueSubmeshIndices.empty() && instance.TransparentSubmeshIndices.empty()
                && instance.TransmissiveSubmeshIndices.empty();
        }

        // True when rays have to judge its triangles: it has a cutout or glass
        bool HasAlpha(const ModelRenderInstance& instance, bool transmissionIsGlass)
        {
            // Some of its submeshes are glass to rays because light goes through them (only where the renderer draws them
            // as glass; and a transmission override makes its submeshes glass, like the alpha override does)
            const bool transmissionGlass = transmissionIsGlass && instance.TransmissionEnabled
                && (instance.ModelData->HasTransmission || instance.AnyOverrideTransmission);
            return instance.ModelData->HasAlphaGeometry || instance.AnyOverrideAlpha || transmissionGlass;
        }
    }

    bool SceneTLAS::HoldsAlphaGeometry(const RenderData& renderData, bool transmissionIsGlass)
    {
        return std::any_of(renderData.Models.begin(), renderData.Models.end(), [transmissionIsGlass](const ModelRenderInstance& instance) {
            return instance.ModelData && !IsEmpty(instance) && HasAlpha(instance, transmissionIsGlass);
        });
    }

    void SceneTLAS::Build(IDeviceContext* pContext, const RenderData& renderData, bool transmissionIsGlass)
    {
        if (!m_pTLAS) return;

        std::vector<TLASBuildInstanceData> Instances;
        Instances.reserve(renderData.Models.size());

        // TLASBuildInstanceData only points at its name, so the strings must outlive BuildTLAS
        std::vector<std::string> InstanceNames;
        InstanceNames.reserve(renderData.Models.size());

        std::vector<SceneGeometryRecord> GeometryRecords;
        if (m_WriteGeometryRecords) GeometryRecords.reserve(renderData.Models.size());

        bool hasGlass = false;
        bool hasAlphaGeometry = false;

        for (size_t i = 0; i < renderData.Models.size(); ++i) {
            const auto& modelInstance = renderData.Models[i];

            // Catch models loaded during deferred rendering and build their BLAS now
            if (!modelInstance.ModelData->pBLAS) {
                ModelManager::GetInstance().BuildBLAS(modelInstance.ModelData);
            }

            if (!modelInstance.ModelData->pBLAS || IsEmpty(modelInstance)) continue;

            TLASBuildInstanceData tlasInst{};

            InstanceNames.push_back("ModelInstance_" + std::to_string(i));
            tlasInst.InstanceName = InstanceNames.back().c_str();

            tlasInst.pBLAS = modelInstance.ModelData->pBLAS;
            tlasInst.CustomId = static_cast<Uint32>(i);
            if (m_WriteGeometryRecords) {
                // The shader reads a hit's record at InstanceID + GeometryIndex.
                // (A custom ID has 24 bits: room for 16 million records, far beyond what the TLAS's instance limit allows.)
                tlasInst.CustomId = static_cast<Uint32>(GeometryRecords.size());
                AppendGeometryRecords(modelInstance, transmissionIsGlass, GeometryRecords);
            }
            // A model whose geometry is flagged opaque is solid to rays; an object (or a submesh of it) turned into glass by the
            // alpha or transmission override isn't, so its triangles are handed to the shader to judge
            const bool overriddenToGlass = modelInstance.AnyOverrideAlpha
                || (transmissionIsGlass && modelInstance.TransmissionEnabled && modelInstance.AnyOverrideTransmission);
            tlasInst.Flags = overriddenToGlass ? RAYTRACING_INSTANCE_FORCE_NO_OPAQUE : RAYTRACING_INSTANCE_NONE;
            tlasInst.Mask = 0xFF;

            // 3x4 row-major transform from the column-major world matrix
            const glm::mat4& world = modelInstance.WorldTransform;
            float* pTransformData = reinterpret_cast<float*>(&tlasInst.Transform);
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 4; ++col) {
                    pTransformData[row * 4 + col] = world[col][row];
                }
            }

            Instances.push_back(tlasInst);
            if (!modelInstance.TransparentSubmeshIndices.empty() || (transmissionIsGlass && !modelInstance.TransmissiveSubmeshIndices.empty())) hasGlass = true;
            if (HasAlpha(modelInstance, transmissionIsGlass)) hasAlphaGeometry = true;
        }

        // An empty build would pass a null pInstances; the previous frame's TLAS stays valid instead
        if (Instances.empty()) return;
        m_HasGlass = hasGlass;
        m_HasAlphaGeometry = hasAlphaGeometry;

        // Rebuilt together with the TLAS, since the instances' custom IDs point into it
        if (m_WriteGeometryRecords) {
            m_GeometryRecords.Assign(pContext, GeometryRecords.data(), static_cast<Uint32>(GeometryRecords.size()));
        }

        EnsureInstanceBufferSize(Instances.size() * sizeof(TLASBuildInstanceData));

        BuildTLASAttribs BuildAttribs;
        BuildAttribs.pTLAS = m_pTLAS;
        BuildAttribs.pInstances = Instances.data();
        BuildAttribs.InstanceCount = static_cast<Uint32>(Instances.size());
        BuildAttribs.pInstanceBuffer = m_pInstanceBuffer;
        BuildAttribs.pScratchBuffer = m_pScratchBuffer;

        BuildAttribs.TLASTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        BuildAttribs.BLASTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        BuildAttribs.InstanceBufferTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
        BuildAttribs.ScratchBufferTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;

        pContext->BuildTLAS(BuildAttribs);
        m_Built = true;
    }

}
