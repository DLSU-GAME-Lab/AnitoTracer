#pragma once
#include "ModelStructs.hpp"
#include "SceneGeometryPool.hpp"
#include "AnimeMeshData.hpp"
#include "AssetLoading/AssetLoader.hpp"
#include "AssetJobLoader.hpp"

#include <functional>
#include <mutex>
#include <span>

class ModelManager : public gbe::AssetLoader<Model> {
public:
    static ModelManager& GetInstance() {
        static ModelManager instance;
        instance.AssignSelfAsLoader();
        return instance;
    }

    // Must be called once before loading any models
    // isRayTracingEnabled dictates if BLAS building and buffer RT flags are applied.
    void Initialize(IRenderDevice* pDevice, IDeviceContext* mContext, bool isRayTracingEnabled = false);

    // Returns a pointer to the cached model, or loads it if not present.
    // Creates standard buffers but defers Ray Tracing BLAS generation.
    Model* LoadModel(const std::string& filepath);

    // Starts the slow, device-free half of LoadModel on the job threads (AssetJobLoader): reading the file, converting
    // its meshes and decoding its textures. A later LoadModel of the same path finds that done, or waits for what is
    // left. Optional: LoadModel does all of it itself when nothing was prefetched. Main thread. Needs no device, so it
    // may come before Initialize. Does nothing for a model that is loaded or already asked for.
    void PrefetchModel(const std::string& filepath);

    // Hardware Ray Tracing stage: Builds the Bottom-Level Acceleration Structure (BLAS)
    // Call this after loading if the model will be used in a ray tracing pipeline.
    void BuildBLAS(Model* pModel);

    // Returns a cached texture view, or loads it.
    // isSRGB should be true only for color data (e.g. base color/emissive maps).
    // Normal maps, metallic/roughness maps, and AO maps store linear data and
    // must be loaded with isSRGB = false, otherwise the gamma decode curve
    // will distort values (especially near the 0.5 "flat" midpoint used by
    // normal maps), causing incorrect lighting/normals.
    ITextureView* LoadTexture(const std::string& filepath, bool isSRGB = false);

    // True when a texture loaded by LoadTexture has see-through texels (a fence's gaps, the area around a leaf).
    // Judged when it was loaded. Tells cutout materials from opaque ones in formats that don't say.
    bool HasCutoutAlpha(ITextureView* pTexture) const;

    // Ideally for Skyboxes
    ITextureView* LoadCubemap(const std::string& filepath, bool isSRGB = true);

    // Clears the cache and releases Vulkan resources
    void ClearCache();

    void SetRayTracingEnabled(bool is_enabled) { m_isRayTracingEnabled = is_enabled; }

    // Every loaded model's geometry and material textures in the form ray hits read them (shaded reflections)
    SceneGeometryPool& GetSceneGeometryPool() { return m_ScenePool; }

private:
    ModelManager() = default;
    ~ModelManager() { ClearCache(); }
    ModelManager(const ModelManager&) = delete;
    ModelManager& operator=(const ModelManager&) = delete;

    void LoadDefaultWhite();

    // ---- Loading is in two halves (see AssetJobLoader). What reads and converts files touches no engine object and
    // may run on a job thread; what creates GPU objects and fills the caches is for the main thread. ----

    // A texture file, read and decoded, ready to become a GPU texture
    struct DecodedTexture {
        std::string cacheKey;                       // what the texture is stored and found under
        std::string label;                          // for messages
        RefCntAutoPtr<ITextureLoader> loader;       // the image as the file has it (null if it could not be read), or...
        std::vector<std::vector<Uint8>> levels;     // ...a normal map made from a height map: RGBA8, one entry per mip
        Uint32 width = 0;                           // of the first level
        Uint32 height = 0;
        bool hasCutout = false;                     // has see-through texels (see HasCutoutAlpha)
    };

    // A model's file read and its meshes converted: everything LoadModel needs that is not a GPU object
    struct PreparedModel {
        std::string fullPath;
        std::string modelDir;                       // with the trailing slash
        std::string error;                          // why there is no scene
        std::unique_ptr<Assimp::Importer> importer; // owns the scene
        const aiScene* scene = nullptr;
        std::unique_ptr<Model> model;               // submeshes, bounds and collision data
        std::vector<Vertex> vertices;
        std::vector<Uint32> indices;
        std::vector<AnimeVertexData> animeData;
    };

    // What a material can give a texture slot, and whether the texture holds colors (gamma encoded)
    struct TextureSlot {
        aiTextureType type;
        bool srgb;
    };
    enum class MaterialSlot { BaseColor, MetallicRoughness, Normal, Occlusion, Emissive };
    static std::span<const TextureSlot> SlotTypes(MaterialSlot slot);

    // Safe on any thread
    static DecodedTexture DecodeTextureFile(const std::string& filepath, bool isSRGB);
    static DecodedTexture DecodeTextureMemory(const void* data, size_t size, const std::string& name, bool isSRGB);
    static DecodedTexture DecodeBumpFile(const std::string& path, float bumpScale);
    static void BuildNormalMapLevels(ITextureLoader* pHeight, float bumpScale, DecodedTexture& decoded);
    PreparedModel PrepareModel(const std::string& filepath, bool requestTextures);
    void RequestMaterialTextures(const aiScene* pScene, const std::string& modelPath, const std::string& modelDir);
    bool RequestTextureOfType(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, aiTextureType type,
        const std::string& modelDir, bool isSRGB);
    void RequestBumpTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, const std::string& modelDir);
    void RequestTexture(const std::string& cacheKey, const std::string& label, std::function<DecodedTexture()> decode);
    bool IsTextureKnown(const std::string& cacheKey);

    // Main thread only
    // Makes the texture of a decoded image and caches it under its own key and requestKey. Null if it could not be made.
    ITextureView* CommitTexture(DecodedTexture&& decoded, const std::string& requestKey);
    RefCntAutoPtr<ITexture> CreateTextureFromLevels(const DecodedTexture& decoded);
    ITextureView* FindTexture(const std::string& cacheKey) const;
    // True if a prefetching job asked for (or the main thread already made) this texture; waits until it is made
    bool WaitForTexture(const std::string& cacheKey);
    PreparedModel TakePreparedModel(const std::string& filepath);

    // A material's texture for one use: the first of the kinds SlotTypes lists that the material has and that loads
    ITextureView* LoadSlotTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material,
        const std::string& modelDir, bool& outHasProperty, MaterialSlot slot);

    // A material's texture of one kind: a file next to the model, or an image embedded in it (GLB files, glTF data
    // URIs), which assimp names "*0", "*1" and so on. modelPath tells embedded images of different models apart.
    ITextureView* LoadMaterialTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, aiTextureType type,
        const std::string& modelDir, bool& outHasProperty, bool isSRGB = false);

    // An image stored inside the model file as PNG or JPEG data. name keeps it apart from the other images in the cache.
    ITextureView* LoadEmbeddedTexture(const aiTexture* pEmbedded, const std::string& name, bool isSRGB);

    // A material's bump texture (OBJ's map_bump / bump, in assimp's "height" slot). Some models put a normal map there,
    // others a height map. A normal map is loaded like any other; a height map, told apart by being gray, is turned into
    // the normal map the shaders read.
    ITextureView* LoadBumpTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material,
        const std::string& modelDir, bool& outHasProperty);

    // --- Refactored Pipeline Stages ---

    /// <summary>
    /// Processes materials from the Assimp scene and populates the model's PBR properties.
    /// </summary>
    /// <param name="pScene">Pointer to the imported Assimp scene.</param>
    /// <param name="pModel">Pointer to the model being populated.</param>
    /// <param name="modelDir">Directory path of the model for texture loading.</param>
    void ProcessMaterials(const aiScene* pScene, Model* pModel, const std::string& modelDir, const std::string& modelPath);

    /// <summary>
    /// Extracts vertices and indices from the Assimp scene meshes and calculates bounding boxes.
    /// </summary>
    /// <param name="pScene">Pointer to the imported Assimp scene.</param>
    /// <param name="pModel">Pointer to the model being populated.</param>
    /// <param name="outVertices">Output vector containing the aggregated vertex data.</param>
    /// <param name="outIndices">Output vector containing the aggregated index data.</param>
    void ProcessMeshes(const aiScene* pScene, Model* pModel, std::vector<Vertex>& outVertices, std::vector<Uint32>& outIndices);

    /// <summary>
    /// Allocates and initializes Diligent hardware buffers for the model's geometry.
    /// </summary>
    /// <param name="pModel">Pointer to the model receiving the hardware buffers.</param>
    /// <param name="vertices">Vector containing the populated vertex data.</param>
    /// <param name="indices">Vector containing the populated index data.</param>
    /// <param name="animeData">The Anime renderer's second vertex stream, one entry per vertex (BuildAnimeVertexData).</param>
    void CreateHardwareBuffers(Model* pModel, const std::vector<Vertex>& vertices, const std::vector<Uint32>& indices,
        const std::vector<AnimeVertexData>& animeData);

    IRenderDevice* m_pDevice = nullptr;
    IDeviceContext* pContext = nullptr;
    bool m_isRayTracingEnabled = false;

    std::unordered_map<std::string, std::unique_ptr<Model>> m_ModelCache;
    std::unordered_map<std::string, RefCntAutoPtr<ITextureView>> m_TextureCache;
    std::unordered_set<const ITextureView*> m_CutoutTextures;

    // Models being prepared on the job threads, by path. Main thread only.
    std::unordered_map<std::string, AssetJobLoader::Ticket<PreparedModel>> m_PrefetchedModels;

    // The textures asked for by job threads (and so by anyone), by cache key. A ticket that was never valid marks a
    // texture the main thread made itself. Job threads add to it; guarded by the mutex.
    std::mutex m_TextureRequestMutex;
    std::unordered_map<std::string, AssetJobLoader::Ticket<DecodedTexture>> m_TextureRequests;

    // Default white tex
    RefCntAutoPtr<ITextureView> m_pDefaultTextureView;

    SceneGeometryPool m_ScenePool;
};
