#include "ModelManager.hpp"
#include "AnimeMeshData.hpp"
#include <iostream>
#include <filesystem>
#include <algorithm>

void ModelManager::Initialize(IRenderDevice* pDevice, IDeviceContext* mContext, bool isRayTracingEnabled) {
    m_pDevice = pDevice;
    pContext = mContext;
    m_isRayTracingEnabled = isRayTracingEnabled;

    LoadDefaultWhite();
    m_ScenePool.Initialize(pDevice, isRayTracingEnabled);
}

/// <summary>
/// Create a 1x1 Default white tex
/// </summary>
void ModelManager::LoadDefaultWhite() {
    TextureDesc TexDesc{};
    TexDesc.Name = "Default White Texture";
    TexDesc.Type = RESOURCE_DIM_TEX_2D;
    TexDesc.Width = 1;
    TexDesc.Height = 1;
    TexDesc.Format = TEX_FORMAT_RGBA8_UNORM_SRGB;
    TexDesc.BindFlags = BIND_SHADER_RESOURCE;
    TexDesc.Usage = USAGE_IMMUTABLE;

    Uint32 WhitePixel = 0xFFFFFFFF; // Pure white RGBA
    TextureSubResData SubresData[] = { { &WhitePixel, 4 } };
    TextureData InitData(SubresData, 1);

    RefCntAutoPtr<ITexture> pDefaultTex;
    m_pDevice->CreateTexture(TexDesc, &InitData, &pDefaultTex);
    m_pDefaultTextureView = pDefaultTex->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
}

namespace {
    // Only color data (base color, emissive) is gamma decoded. Normal, metallic-roughness and AO maps are linear:
    // reading them as sRGB would distort them, most visibly the "flat" middle of a normal map.
    TextureLoadInfo MakeTextureLoadInfo(bool isSRGB) {
        TextureLoadInfo loadInfo{};
        loadInfo.IsSRGB = isSRGB;
        loadInfo.GenerateMips = true;
        loadInfo.Format = isSRGB ? Diligent::TEX_FORMAT_RGBA8_UNORM_SRGB : Diligent::TEX_FORMAT_RGBA8_UNORM;
        return loadInfo;
    }
}

namespace {
    std::string TextureKey(const std::string& name, bool isSRGB) {
        return name + (isSRGB ? "|srgb" : "|linear");
    }

    // A bump file read as a height map (OBJ's map_bump): the same file makes another normal map for another "-bm"
    std::string BumpKey(const std::string& path, float bumpScale) {
        return path + "|height|" + std::to_string(bumpScale);
    }

    // Does the picture have gaps? A few stray see-through texels (an antialiased edge) don't count; a fence's or
    // a leaf card's surroundings do. Only the top mip is looked at. Only plain 8-bit RGBA can be read this way: the
    // loader forced RGBA8 on PNG, JPEG and the like, but a DDS keeps its own format (compressed, one channel, ...),
    // and reading that as RGBA8 runs off the end of its data. The CrossHatch noise textures are such DDS files.
    bool HasSeeThroughTexels(ITextureLoader* pLoader) {
        const TextureDesc& desc = pLoader->GetTextureDesc();
        const TextureSubResData& top = pLoader->GetSubresourceData(0, 0);
        const bool isRGBA8 = desc.Format == TEX_FORMAT_RGBA8_UNORM || desc.Format == TEX_FORMAT_RGBA8_UNORM_SRGB;
        if (!top.pData || !isRGBA8 || desc.Type != RESOURCE_DIM_TEX_2D || top.Stride < static_cast<Uint64>(desc.Width) * 4) {
            return false;
        }

        const Uint8* rows = static_cast<const Uint8*>(top.pData);
        Uint64 clear = 0;
        for (Uint32 y = 0; y < desc.Height; ++y) {
            const Uint8* row = rows + static_cast<Uint64>(y) * top.Stride;
            for (Uint32 x = 0; x < desc.Width; ++x) {
                if (row[x * 4 + 3] < 128) ++clear;
            }
        }
        return clear * 500 > static_cast<Uint64>(desc.Width) * desc.Height;
    }
}

ITextureView* ModelManager::FindTexture(const std::string& cacheKey) const {
    const auto it = m_TextureCache.find(cacheKey);
    return it != m_TextureCache.end() ? it->second.RawPtr() : nullptr;
}

ModelManager::DecodedTexture ModelManager::DecodeTextureFile(const std::string& filepath, bool isSRGB) {
    DecodedTexture decoded;
    decoded.cacheKey = TextureKey(filepath, isSRGB);
    decoded.label = filepath;

    const std::string fullPath = std::filesystem::path(filepath).string();
    CreateTextureLoaderFromFile(fullPath.c_str(), IMAGE_FILE_FORMAT_UNKNOWN, MakeTextureLoadInfo(isSRGB), &decoded.loader);
    if (decoded.loader) decoded.hasCutout = HasSeeThroughTexels(decoded.loader);
    return decoded;
}

ModelManager::DecodedTexture ModelManager::DecodeTextureMemory(const void* data, size_t size, const std::string& name, bool isSRGB) {
    DecodedTexture decoded;
    decoded.cacheKey = TextureKey(name, isSRGB);
    decoded.label = name;

    CreateTextureLoaderFromMemory(data, size, /*MakeCopy*/ true, MakeTextureLoadInfo(isSRGB), &decoded.loader);
    if (decoded.loader) decoded.hasCutout = HasSeeThroughTexels(decoded.loader);
    return decoded;
}

ITextureView* ModelManager::LoadTexture(const std::string& filepath, bool isSRGB) {
    // Check cache first (cache key includes sRGB-ness to avoid returning a
    // texture loaded with the wrong gamma interpretation)
    const std::string cacheKey = TextureKey(filepath, isSRGB);
    if (ITextureView* cached = FindTexture(cacheKey)) {
        return cached;
    }

    // A prefetched model has had it decoded on a job thread, or is doing so now: take that instead of decoding it again
    if (WaitForTexture(cacheKey)) {
        return FindTexture(cacheKey);
    }

    return CommitTexture(DecodeTextureFile(filepath, isSRGB), cacheKey);
}

ITextureView* ModelManager::LoadEmbeddedTexture(const aiTexture* pEmbedded, const std::string& name, bool isSRGB) {
    const std::string cacheKey = TextureKey(name, isSRGB);
    if (ITextureView* cached = FindTexture(cacheKey)) {
        return cached;
    }
    if (WaitForTexture(cacheKey)) {
        return FindTexture(cacheKey);
    }

    if (!pEmbedded || !pEmbedded->pcData) {
        return nullptr;
    }

    // glTF and GLB keep their images as PNG or JPEG data: mHeight is 0 and mWidth is the size in bytes
    if (pEmbedded->mHeight != 0) {
        std::cerr << "Embedded texture is not a compressed image, skipped: " << name << std::endl;
        return nullptr;
    }

    return CommitTexture(DecodeTextureMemory(pEmbedded->pcData, pEmbedded->mWidth, name, isSRGB), cacheKey);
}

ITextureView* ModelManager::CommitTexture(DecodedTexture&& decoded, const std::string& requestKey) {
    // The same image may have been made already (by a request that ran before this one, or under another key)
    if (ITextureView* existing = FindTexture(decoded.cacheKey)) {
        if (requestKey != decoded.cacheKey) m_TextureCache.emplace(requestKey, existing);
        return existing;
    }

    RefCntAutoPtr<ITexture> pTexture;
    if (m_pDevice) {
        if (decoded.loader) {
            decoded.loader->CreateTexture(m_pDevice, &pTexture);
        }
        else if (!decoded.levels.empty()) {
            pTexture = CreateTextureFromLevels(decoded);
        }
    }

    if (!pTexture) {
        std::cerr << (decoded.levels.empty() ? "Failed to load texture: " : "Failed to make a normal map from: ") << decoded.label << std::endl;
        return nullptr;
    }
    if (!decoded.levels.empty()) {
        std::cout << "[Info] Height map turned into a normal map: " << decoded.label << std::endl;
    }

    RefCntAutoPtr<ITextureView> pSRV(pTexture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    if (decoded.hasCutout) m_CutoutTextures.insert(pSRV.RawPtr());

    m_TextureCache.emplace(decoded.cacheKey, pSRV);
    if (requestKey != decoded.cacheKey) m_TextureCache.emplace(requestKey, pSRV);

    // Made: no prefetching job needs to ask for it any more
    {
        std::lock_guard lock(m_TextureRequestMutex);
        m_TextureRequests.try_emplace(requestKey);
        m_TextureRequests.try_emplace(decoded.cacheKey);
    }
    return pSRV;
}

void ModelManager::RequestTexture(const std::string& cacheKey, const std::string& label, std::function<DecodedTexture()> decode) {
    std::lock_guard lock(m_TextureRequestMutex);
    if (m_TextureRequests.count(cacheKey) != 0) return;

    // The decoding runs on a job thread; the texture is made on the main thread, while it waits for something or
    // once per frame (AssetJobLoader)
    m_TextureRequests.emplace(cacheKey, AssetJobLoader::GetInstance().Load("texture " + label, std::move(decode),
        [this, cacheKey](DecodedTexture&& decoded) { CommitTexture(std::move(decoded), cacheKey); }));
}

bool ModelManager::IsTextureKnown(const std::string& cacheKey) {
    std::lock_guard lock(m_TextureRequestMutex);
    return m_TextureRequests.count(cacheKey) != 0;
}

bool ModelManager::WaitForTexture(const std::string& cacheKey) {
    AssetJobLoader::Ticket<DecodedTexture> ticket;
    {
        std::lock_guard lock(m_TextureRequestMutex);
        const auto it = m_TextureRequests.find(cacheKey);
        if (it == m_TextureRequests.end()) return false;
        ticket = it->second;
    }

    // An empty ticket marks a texture that was made right away: there is nothing to wait for
    if (ticket.IsValid()) ticket.Wait();
    return true;
}

namespace {
    bool IsGltfPath(const std::string& path) {
        std::string extension = std::filesystem::path(path).extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension == ".gltf" || extension == ".glb";
    }

    // A height map is gray. A normal map never is: even where it is flat it is light blue. (Under 1% of colored texels
    // still counts as gray, for the color noise a JPEG adds.) Only 8-bit RGBA can be judged, which is what PNG, JPEG and
    // the like are loaded as.
    bool IsHeightMap(ITextureLoader* pLoader) {
        const TextureDesc& desc = pLoader->GetTextureDesc();
        const TextureSubResData& top = pLoader->GetSubresourceData(0, 0);
        if (!top.pData || desc.Format != Diligent::TEX_FORMAT_RGBA8_UNORM || desc.Type != RESOURCE_DIM_TEX_2D
            || top.Stride < static_cast<Uint64>(desc.Width) * 4) {
            return false;
        }

        const Uint8* rows = static_cast<const Uint8*>(top.pData);
        Uint64 colored = 0;
        for (Uint32 y = 0; y < desc.Height; ++y) {
            const Uint8* row = rows + static_cast<Uint64>(y) * top.Stride;
            for (Uint32 x = 0; x < desc.Width; ++x) {
                const Uint8* texel = row + x * 4;
                if (std::max({ texel[0], texel[1], texel[2] }) - std::min({ texel[0], texel[1], texel[2] }) > 8) ++colored;
            }
        }
        return colored * 100 < static_cast<Uint64>(desc.Width) * desc.Height;
    }

    float3 DecodeNormal(const Uint8* texel) {
        return float3(texel[0], texel[1], texel[2]) * (2.0f / 255.0f) - float3(1.0f, 1.0f, 1.0f);
    }

    void EncodeNormal(const float3& normal, Uint8* texel) {
        texel[0] = static_cast<Uint8>((normal.x * 0.5f + 0.5f) * 255.0f + 0.5f);
        texel[1] = static_cast<Uint8>((normal.y * 0.5f + 0.5f) * 255.0f + 0.5f);
        texel[2] = static_cast<Uint8>((normal.z * 0.5f + 0.5f) * 255.0f + 0.5f);
        texel[3] = 255;
    }
}

ITextureView* ModelManager::LoadBumpTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material,
    const std::string& modelDir, bool& outHasProperty) {
    aiString texPath;
    if (material->GetTextureCount(aiTextureType_HEIGHT) == 0 ||
        material->GetTexture(aiTextureType_HEIGHT, 0, &texPath) != AI_SUCCESS || texPath.length == 0) {
        return nullptr;
    }
    // An image stored inside the model file is taken as the normal map it is meant to be
    if (pScene->GetEmbeddedTexture(texPath.C_Str())) {
        return LoadMaterialTexture(pScene, modelPath, material, aiTextureType_HEIGHT, modelDir, outHasProperty, false);
    }
    outHasProperty = true;

    float bumpScale = 1.0f; // OBJ's "-bm"
    material->Get(AI_MATKEY_BUMPSCALING, bumpScale);

    const std::string path = modelDir + texPath.C_Str();
    const std::string heightKey = BumpKey(path, bumpScale);
    if (ITextureView* cached = FindTexture(heightKey)) {
        return cached;
    }
    if (WaitForTexture(heightKey)) {
        return FindTexture(heightKey);
    }

    return CommitTexture(DecodeBumpFile(path, bumpScale), heightKey);
}

ModelManager::DecodedTexture ModelManager::DecodeBumpFile(const std::string& path, float bumpScale) {
    DecodedTexture decoded;
    decoded.label = path;

    RefCntAutoPtr<ITextureLoader> pLoader;
    CreateTextureLoaderFromFile(path.c_str(), IMAGE_FILE_FORMAT_UNKNOWN, MakeTextureLoadInfo(false), &pLoader);
    if (pLoader && IsHeightMap(pLoader)) {
        decoded.cacheKey = BumpKey(path, bumpScale);
        BuildNormalMapLevels(pLoader, bumpScale, decoded);
        return decoded;
    }

    // A normal map after all: the same texture LoadTexture(path, false) gives
    decoded.cacheKey = TextureKey(path, false);
    decoded.loader = pLoader;
    if (pLoader) decoded.hasCutout = HasSeeThroughTexels(pLoader);
    return decoded;
}

void ModelManager::BuildNormalMapLevels(ITextureLoader* pHeight, float bumpScale, DecodedTexture& decoded) {
    const TextureDesc& source = pHeight->GetTextureDesc();
    const TextureSubResData& top = pHeight->GetSubresourceData(0, 0);
    const int width = static_cast<int>(source.Width);
    const int height = static_cast<int>(source.Height);
    const Uint8* rows = static_cast<const Uint8*>(top.pData);

    // Heights from 0 (black) to 1 (white), repeating past the edges as the texture does
    auto sample = [&](int x, int y) {
        x = (x + width) % width;
        y = (y + height) % height;
        return rows[static_cast<Uint64>(y) * top.Stride + static_cast<Uint64>(x) * 4] / 255.0f;
    };

    // The file doesn't say how deep its relief is. Black to white is taken as 1/256 of the texture's longer side,
    // times the material's bump multiplier, which gives slopes in the range hand-made normal maps have.
    const float strength = std::max(width, height) / 256.0f * bumpScale;

    std::vector<std::vector<Uint8>>& levels = decoded.levels;
    levels.assign(1, std::vector<Uint8>(static_cast<size_t>(width) * height * 4));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            // Sobel: how much the surface rises per texel to the right and down the image
            const float right = ((sample(x + 1, y - 1) + 2.0f * sample(x + 1, y) + sample(x + 1, y + 1))
                - (sample(x - 1, y - 1) + 2.0f * sample(x - 1, y) + sample(x - 1, y + 1))) / 8.0f;
            const float down = ((sample(x - 1, y + 1) + 2.0f * sample(x, y + 1) + sample(x + 1, y + 1))
                - (sample(x - 1, y - 1) + 2.0f * sample(x, y - 1) + sample(x + 1, y - 1))) / 8.0f;
            // A normal leans away from where the surface rises. Green points up the image, hence the sign of `down`.
            const float3 normal = normalize(float3(-right * strength, down * strength, 1.0f));
            EncodeNormal(normal, &levels[0][(static_cast<size_t>(y) * width + x) * 4]);
        }
    }

    // Mips: the average direction of each 2x2 block
    for (int w = width, h = height; w > 1 || h > 1;) {
        const int nextW = std::max(w / 2, 1);
        const int nextH = std::max(h / 2, 1);
        std::vector<Uint8> next(static_cast<size_t>(nextW) * nextH * 4);
        const std::vector<Uint8>& previous = levels.back();
        for (int y = 0; y < nextH; ++y) {
            for (int x = 0; x < nextW; ++x) {
                float3 sum(0.0f, 0.0f, 0.0f);
                for (int j = 0; j < 2; ++j) {
                    for (int i = 0; i < 2; ++i) {
                        const int px = std::min(2 * x + i, w - 1);
                        const int py = std::min(2 * y + j, h - 1);
                        sum += DecodeNormal(&previous[(static_cast<size_t>(py) * w + px) * 4]);
                    }
                }
                EncodeNormal(normalize(sum), &next[(static_cast<size_t>(y) * nextW + x) * 4]);
            }
        }
        levels.push_back(std::move(next));
        w = nextW;
        h = nextH;
    }

    decoded.width = source.Width;
    decoded.height = source.Height;
}

RefCntAutoPtr<ITexture> ModelManager::CreateTextureFromLevels(const DecodedTexture& decoded) {
    std::vector<TextureSubResData> subresources;
    for (size_t level = 0; level < decoded.levels.size(); ++level) {
        subresources.push_back({ decoded.levels[level].data(), static_cast<Uint64>(std::max(decoded.width >> level, 1u)) * 4 });
    }

    TextureDesc desc{};
    desc.Name = "Normal map from a height map";
    desc.Type = RESOURCE_DIM_TEX_2D;
    desc.Width = decoded.width;
    desc.Height = decoded.height;
    desc.Format = Diligent::TEX_FORMAT_RGBA8_UNORM;
    desc.MipLevels = static_cast<Uint32>(decoded.levels.size());
    desc.Usage = USAGE_IMMUTABLE;
    desc.BindFlags = BIND_SHADER_RESOURCE;
    TextureData data(subresources.data(), static_cast<Uint32>(subresources.size()));

    RefCntAutoPtr<ITexture> pTexture;
    m_pDevice->CreateTexture(desc, &data, &pTexture);
    return pTexture;
}

bool ModelManager::HasCutoutAlpha(ITextureView* pTexture) const {
    return pTexture && m_CutoutTextures.count(pTexture) != 0;
}

ITextureView* ModelManager::LoadCubemap(const std::string& filepath, bool isSRGB)
{
    // Check cache first, using a unique cubemap identifier to avoid collisions with 2D textures
    std::string cacheKey = filepath + (isSRGB ? "|cubemap_srgb" : "|cubemap_linear");
    auto it = m_TextureCache.find(cacheKey);
    if (it != m_TextureCache.end()) {
        return it->second;
    }

    std::filesystem::path modelFilePath(filepath);
    std::string fullPath = modelFilePath.string();

    // Ensure the file actually exists before sending it to Diligent[cite: 20]
    if (!std::filesystem::exists(modelFilePath)) {
        std::cerr << "[ModelManager] Master, the skybox file is missing! " << fullPath << std::endl;
        return nullptr;
    }

    RefCntAutoPtr<ITexture> pTexture;
    TextureLoadInfo loadInfo{};
    loadInfo.IsSRGB = isSRGB;

    // ✨ Maid's Fix: Do NOT force RGBA8! 
    // Setting it to UNKNOWN lets Diligent read the native compressed format directly from the DDS header.
    loadInfo.Format = Diligent::TEX_FORMAT_UNKNOWN;

    // DDS cubemaps should ideally have mipmaps baked in during export. 
    // We let Diligent generate them just in case they are missing!
    loadInfo.GenerateMips = true;

    // Diligent's utility parses the .dds header and automatically assigns RESOURCE_DIM_TEX_CUBE[cite: 20]
    CreateTextureFromFile(fullPath.c_str(), loadInfo, m_pDevice, &pTexture);

    if (!pTexture) {
        std::cerr << "[ModelManager] Failed to load cubemap (Check if it's a valid DDS!): " << fullPath << std::endl;
        return nullptr;
    }

    // ✨ Maid's Safety Check: Ensure the engine actually created a TextureCube![cite: 20]
    if (pTexture->GetDesc().Type != RESOURCE_DIM_TEX_CUBE) {
        std::cerr << "[ModelManager] Error: Texture is not a cubemap! Did you use a standard 2D image? " << fullPath << std::endl;
        return nullptr;
    }

    RefCntAutoPtr<ITextureView> pSRV(pTexture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));

    // Optimized cache insertion[cite: 20]
    m_TextureCache.emplace(std::move(cacheKey), pSRV);

    return pSRV;
}

ITextureView* ModelManager::LoadMaterialTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, aiTextureType type,
    const std::string& modelDir, bool& outHasProperty, bool isSRGB) {
    aiString texPath;
    if (material->GetTextureCount(type) > 0) {
        if (material->GetTexture(type, 0, &texPath) == AI_SUCCESS && texPath.length > 0) {
            outHasProperty = true;

            // An image inside the model file (GLB, or a glTF with the image as a data URI) is named "*0", "*1", ...
            if (const aiTexture* pEmbedded = pScene->GetEmbeddedTexture(texPath.C_Str())) {
                return LoadEmbeddedTexture(pEmbedded, modelPath + "|" + texPath.C_Str(), isSRGB);
            }

            std::string finalTexPath = modelDir + texPath.C_Str();
            return LoadTexture(finalTexPath, isSRGB);
        }
    }
    return nullptr;
}

std::span<const ModelManager::TextureSlot> ModelManager::SlotTypes(MaterialSlot slot) {
    // The kinds of texture a material may give for each use, best first: the first one the material has is used.
    // glTF packs roughness (green) and metallic (blue) into one image, which has a slot of its own.
    static constexpr TextureSlot baseColor[] = { { aiTextureType_BASE_COLOR, true }, { aiTextureType_DIFFUSE, true } };
    static constexpr TextureSlot metallicRoughness[] = {
        { aiTextureType_GLTF_METALLIC_ROUGHNESS, false }, { aiTextureType_METALNESS, false }, { aiTextureType_DIFFUSE_ROUGHNESS, false } };
    static constexpr TextureSlot normal[] = { { aiTextureType_NORMALS, false } };
    static constexpr TextureSlot occlusion[] = { { aiTextureType_AMBIENT_OCCLUSION, false }, { aiTextureType_LIGHTMAP, false } };
    static constexpr TextureSlot emissive[] = { { aiTextureType_EMISSIVE, true } };

    switch (slot) {
    case MaterialSlot::BaseColor: return baseColor;
    case MaterialSlot::MetallicRoughness: return metallicRoughness;
    case MaterialSlot::Normal: return normal;
    case MaterialSlot::Occlusion: return occlusion;
    case MaterialSlot::Emissive: return emissive;
    }
    return {};
}

ITextureView* ModelManager::LoadSlotTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material,
    const std::string& modelDir, bool& outHasProperty, MaterialSlot slot) {
    for (const TextureSlot& candidate : SlotTypes(slot)) {
        if (ITextureView* pTexture = LoadMaterialTexture(pScene, modelPath, material, candidate.type, modelDir, outHasProperty, candidate.srgb)) {
            return pTexture;
        }
    }
    return nullptr;
}

bool ModelManager::RequestTextureOfType(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, aiTextureType type,
    const std::string& modelDir, bool isSRGB) {
    aiString texPath;
    if (material->GetTextureCount(type) == 0 || material->GetTexture(type, 0, &texPath) != AI_SUCCESS || texPath.length == 0) {
        return false;
    }

    if (const aiTexture* pEmbedded = pScene->GetEmbeddedTexture(texPath.C_Str())) {
        // LoadEmbeddedTexture reports the ones it can't read
        if (!pEmbedded->pcData || pEmbedded->mHeight != 0) return true;

        const std::string name = modelPath + "|" + texPath.C_Str();
        const std::string key = TextureKey(name, isSRGB);
        if (IsTextureKnown(key)) return true;

        // The job reads this after the scene may be gone
        auto bytes = std::make_shared<std::vector<Uint8>>(
            reinterpret_cast<const Uint8*>(pEmbedded->pcData), reinterpret_cast<const Uint8*>(pEmbedded->pcData) + pEmbedded->mWidth);
        RequestTexture(key, name, [bytes, name, isSRGB] { return DecodeTextureMemory(bytes->data(), bytes->size(), name, isSRGB); });
        return true;
    }

    const std::string path = modelDir + texPath.C_Str();
    RequestTexture(TextureKey(path, isSRGB), path, [path, isSRGB] { return DecodeTextureFile(path, isSRGB); });
    return true;
}

void ModelManager::RequestBumpTexture(const aiScene* pScene, const std::string& modelPath, aiMaterial* material, const std::string& modelDir) {
    aiString texPath;
    if (material->GetTextureCount(aiTextureType_HEIGHT) == 0 ||
        material->GetTexture(aiTextureType_HEIGHT, 0, &texPath) != AI_SUCCESS || texPath.length == 0) {
        return;
    }
    if (pScene->GetEmbeddedTexture(texPath.C_Str())) {
        RequestTextureOfType(pScene, modelPath, material, aiTextureType_HEIGHT, modelDir, false);
        return;
    }

    float bumpScale = 1.0f; // OBJ's "-bm"
    material->Get(AI_MATKEY_BUMPSCALING, bumpScale);
    const std::string path = modelDir + texPath.C_Str();
    RequestTexture(BumpKey(path, bumpScale), path, [path, bumpScale] { return DecodeBumpFile(path, bumpScale); });
}

void ModelManager::RequestMaterialTextures(const aiScene* pScene, const std::string& modelPath, const std::string& modelDir) {
    // The same textures ProcessMaterials will ask for, in the same order. One that is missed here is simply decoded
    // by ProcessMaterials itself, as before; one asked for here and never used only costs memory.
    constexpr MaterialSlot slots[] = { MaterialSlot::BaseColor, MaterialSlot::MetallicRoughness, MaterialSlot::Normal,
        MaterialSlot::Occlusion, MaterialSlot::Emissive };

    for (unsigned int i = 0; i < pScene->mNumMaterials; ++i) {
        aiMaterial* material = pScene->mMaterials[i];
        bool hasNormalMap = false;
        for (const MaterialSlot slot : slots) {
            bool found = false;
            for (const TextureSlot& candidate : SlotTypes(slot)) {
                if (RequestTextureOfType(pScene, modelPath, material, candidate.type, modelDir, candidate.srgb)) {
                    found = true;
                    break;
                }
            }
            if (slot == MaterialSlot::Normal) hasNormalMap = found;
        }
        if (!hasNormalMap) RequestBumpTexture(pScene, modelPath, material, modelDir);
    }
}

ModelManager::PreparedModel ModelManager::PrepareModel(const std::string& filepath, bool requestTextures) {
    PreparedModel prepared;
    const std::filesystem::path modelFilePath(filepath);
    prepared.fullPath = modelFilePath.string();

    prepared.importer = std::make_unique<Assimp::Importer>();
    // Optimize for Vulkan/Modern APIs: Triangulate, Gen Normals, Flip UVs (Diligent uses Top-Left UVs)
    unsigned int importFlags = aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_CalcTangentSpace |
        aiProcess_MakeLeftHanded | aiProcess_FlipWindingOrder | aiProcess_JoinIdenticalVertices;
    // (assimp turns glTF's UVs to start at the bottom left like the other formats' before this flips them)
    importFlags |= aiProcess_FlipUVs;
    if (IsGltfPath(prepared.fullPath)) {
        // glTF puts each mesh's place in the scene on its nodes (many models are stored turned or scaled), and a model here
        // is one flat list of meshes, so the nodes' transforms are baked into the vertices
        importFlags |= aiProcess_PreTransformVertices;
    }
    const aiScene* pScene = prepared.importer->ReadFile(prepared.fullPath, importFlags);

    if (!pScene || pScene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !pScene->mRootNode) {
        prepared.error = prepared.importer->GetErrorString();
        return prepared;
    }
    prepared.scene = pScene;

    prepared.modelDir = modelFilePath.parent_path().string();
    if (!prepared.modelDir.empty()) {
        prepared.modelDir += "/";
    }

    // Before the rest of the work, so the textures are being decoded meanwhile
    if (requestTextures) {
        RequestMaterialTextures(pScene, prepared.fullPath, prepared.modelDir);
    }

    prepared.model = std::make_unique<Model>();
    ProcessMeshes(pScene, prepared.model.get(), prepared.vertices, prepared.indices);
    if (!prepared.vertices.empty()) {
        prepared.animeData = BuildAnimeVertexData(prepared.vertices, prepared.indices);
    }

    // CPU-side data for physics mesh colliders
    prepared.model->CollisionData = std::make_shared<CollisionMeshData>();
    prepared.model->CollisionData->vertices.reserve(prepared.vertices.size());
    for (const Vertex& v : prepared.vertices) {
        prepared.model->CollisionData->vertices.emplace_back(v.pos.x, v.pos.y, v.pos.z);
    }
    prepared.model->CollisionData->indices.assign(prepared.indices.begin(), prepared.indices.end());
    return prepared;
}

void ModelManager::PrefetchModel(const std::string& filepath) {
    if (m_ModelCache.count(filepath) != 0 || m_PrefetchedModels.count(filepath) != 0) {
        return;
    }

    const std::string name = "model " + std::filesystem::path(filepath).filename().string();
    m_PrefetchedModels.emplace(filepath, AssetJobLoader::GetInstance().Load(name,
        [this, filepath] { return PrepareModel(filepath, /*requestTextures*/ true); }));
}

ModelManager::PreparedModel ModelManager::TakePreparedModel(const std::string& filepath) {
    const auto it = m_PrefetchedModels.find(filepath);
    if (it == m_PrefetchedModels.end()) {
        return PrepareModel(filepath, /*requestTextures*/ false);
    }

    AssetJobLoader::Ticket<PreparedModel> ticket = it->second;
    m_PrefetchedModels.erase(it);

    // Waits if it is not done, committing the textures that are ready meanwhile
    try {
        return ticket.Take();
    }
    catch (const std::exception& exception) {
        PreparedModel failed;
        failed.error = exception.what();
        return failed;
    }
}

Model* ModelManager::LoadModel(const std::string& filepath) {
    if (!m_pDevice) {
        std::cerr << "ModelManager not initialized with RenderDevice!" << std::endl;
        return nullptr;
    }

    // Check cache
    auto it = m_ModelCache.find(filepath);
    if (it != m_ModelCache.end()) {
        return it->second.get();
    }

    // The file read and the meshes converted: on a job thread already if the model was prefetched, else right here
    PreparedModel prepared = TakePreparedModel(filepath);
    if (!prepared.scene || !prepared.model) {
        std::cerr << "Assimp error: " << prepared.error << std::endl;
        return nullptr;
    }
    Model* pModel = prepared.model.get();

    // --- Pipeline Stages (what touches the device, on the main thread) ---
    ProcessMaterials(prepared.scene, pModel, prepared.modelDir, prepared.fullPath);
    CreateHardwareBuffers(pModel, prepared.vertices, prepared.indices, prepared.animeData);

    // Only build if raytracing is enabled
    if (m_isRayTracingEnabled) {
        BuildBLAS(pModel);
    }

    // Optimized cache insertion
    m_ModelCache.emplace(filepath, std::move(prepared.model));

    return pModel;
}

void ModelManager::ProcessMaterials(const aiScene* pScene, Model* pModel, const std::string& modelDir, const std::string& modelPath) {
    const bool isGltf = IsGltfPath(modelPath);
    pModel->Materials.resize(pScene->mNumMaterials);
    pModel->MaterialColors.resize(pScene->mNumMaterials, float4(1.0f, 1.0f, 1.0f, 1.0f));
    pModel->PBRMaterials.resize(pScene->mNumMaterials);

    bool modelHasAnyPBR = false;
    bool modelHasTransparency = false;
    bool modelHasAlphaGeometry = false;
    bool modelHasTransmission = false;

    for (unsigned int i = 0; i < pScene->mNumMaterials; i++) {
        aiMaterial* material = pScene->mMaterials[i];
        PBRMaterial& pbrMat = pModel->PBRMaterials[i];
        bool currentMatHasPBR = false;

        aiColor4D color(1.0f, 1.0f, 1.0f, 1.0f);
        if (material->Get(AI_MATKEY_BASE_COLOR, color) == AI_SUCCESS ||
            material->Get(AI_MATKEY_COLOR_DIFFUSE, color) == AI_SUCCESS) {
            pbrMat.BaseColorFactor = float4(color.r, color.g, color.b, color.a);
        }

        // OBJ and FBX give the opacity as a number of its own (d, Tr)
        float opacity = 1.0f;
        const bool hasOpacity = material->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS;

        float refractiveIndex = 1.5f;
        if (material->Get(AI_MATKEY_REFRACTI, refractiveIndex) == AI_SUCCESS) {
            pbrMat.IOR = std::clamp(refractiveIndex, 1.0f, 3.0f);
        }

        // Metallic / Roughness Factors
        float metallic = 0.0f;
        if (material->Get(AI_MATKEY_METALLIC_FACTOR, metallic) == AI_SUCCESS) {
            pbrMat.MetallicFactor = metallic;
            currentMatHasPBR = true;
        }

        float roughness = 1.0f;
        const bool hasRoughness = material->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness) == AI_SUCCESS;
        if (hasRoughness) {
            pbrMat.RoughnessFactor = roughness;
            currentMatHasPBR = true;
        }

        // Texture extraction with standardized fallbacks
        pbrMat.BaseColor = LoadSlotTexture(pScene, modelPath, material, modelDir, currentMatHasPBR, MaterialSlot::BaseColor);

        // Alpha mode. glTF names it. OBJ and FBX don't, so it is worked out from the opacity and the base color map:
        // a see-through factor means glass, a map with gaps means a cutout, and anything else is opaque.
        aiString alphaModeName;
        if (material->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaModeName) == AI_SUCCESS) {
            const std::string mode = alphaModeName.C_Str();
            if (mode == "MASK") {
                pbrMat.AlphaMode = MaterialAlphaMode::Mask;
                float cutoff = 0.5f;
                material->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff);
                pbrMat.AlphaCutoff = std::clamp(cutoff, 0.01f, 1.0f);
            }
            else if (mode == "BLEND") {
                pbrMat.AlphaMode = MaterialAlphaMode::Blend;
            }
        }
        else if (!isGltf && (pbrMat.BaseColorFactor.a < 1.0f || (hasOpacity && opacity < 1.0f))) {
            pbrMat.AlphaMode = MaterialAlphaMode::Blend;
            // The opacity is a number of its own, apart from the color's alpha (which these formats leave at 1)
            if (hasOpacity) pbrMat.BaseColorFactor.a *= opacity;
        }
        else if (!isGltf && HasCutoutAlpha(pbrMat.BaseColor)) {
            pbrMat.AlphaMode = MaterialAlphaMode::Mask;
            pbrMat.AlphaCutoff = 0.5f;
        }
        pbrMat.IsTransparent = pbrMat.AlphaMode == MaterialAlphaMode::Blend;
        if (pbrMat.AlphaMode != MaterialAlphaMode::Opaque) modelHasAlphaGeometry = true;
        if (pbrMat.IsTransparent) {
            modelHasTransparency = true;
            // Glass is smooth; formats without a roughness would otherwise leave it at the rough default
            if (!hasRoughness) pbrMat.RoughnessFactor = 0.05f;
        }

        // glTF packs roughness (green) and metallic (blue) into one image, which has a slot of its own
        pbrMat.MetallicRoughness = LoadSlotTexture(pScene, modelPath, material, modelDir, currentMatHasPBR, MaterialSlot::MetallicRoughness);

        pbrMat.Normal = LoadSlotTexture(pScene, modelPath, material, modelDir, currentMatHasPBR, MaterialSlot::Normal);
        if (!pbrMat.Normal) pbrMat.Normal = LoadBumpTexture(pScene, modelPath, material, modelDir, currentMatHasPBR);

        pbrMat.AO = LoadSlotTexture(pScene, modelPath, material, modelDir, currentMatHasPBR, MaterialSlot::Occlusion);

        pbrMat.Emissive = LoadSlotTexture(pScene, modelPath, material, modelDir, currentMatHasPBR, MaterialSlot::Emissive);

        // Emissive color (glTF emissiveFactor, OBJ Ke) and strength (KHR_materials_emissive_strength)
        aiColor3D emissiveColor(0.0f, 0.0f, 0.0f);
        bool hasEmissiveColor = material->Get(AI_MATKEY_COLOR_EMISSIVE, emissiveColor) == AI_SUCCESS;
        pbrMat.EmissiveFactor = float3(emissiveColor.r, emissiveColor.g, emissiveColor.b);

        // A map with no (or black) color would never glow; exporters often leave Ke at 0 next to map_Ke, so let the map through
        if (pbrMat.Emissive && (!hasEmissiveColor || emissiveColor.IsBlack())) {
            pbrMat.EmissiveFactor = float3(1.0f, 1.0f, 1.0f);
        }

        float emissiveStrength = 1.0f;
        if (material->Get(AI_MATKEY_EMISSIVE_INTENSITY, emissiveStrength) == AI_SUCCESS) {
            pbrMat.EmissiveStrength = emissiveStrength;
        }

        // Layers over the base material: a clear coat (KHR_materials_clearcoat), cloth fibres (_sheen) and light passing
        // through (_transmission). The factors only; their maps are not read.
        float clearcoat = 0.0f;
        if (material->Get(AI_MATKEY_CLEARCOAT_FACTOR, clearcoat) == AI_SUCCESS) {
            pbrMat.Clearcoat = std::clamp(clearcoat, 0.0f, 1.0f);
        }
        float clearcoatRoughness = 0.0f;
        if (material->Get(AI_MATKEY_CLEARCOAT_ROUGHNESS_FACTOR, clearcoatRoughness) == AI_SUCCESS) {
            pbrMat.ClearcoatRoughness = std::clamp(clearcoatRoughness, 0.0f, 1.0f);
        }

        aiColor4D sheenColor(0.0f, 0.0f, 0.0f, 1.0f);
        if (material->Get(AI_MATKEY_SHEEN_COLOR_FACTOR, sheenColor) == AI_SUCCESS) {
            pbrMat.SheenColor = float3(std::max(sheenColor.r, 0.0f), std::max(sheenColor.g, 0.0f), std::max(sheenColor.b, 0.0f));
        }
        float sheenRoughness = 0.0f;
        if (material->Get(AI_MATKEY_SHEEN_ROUGHNESS_FACTOR, sheenRoughness) == AI_SUCCESS) {
            pbrMat.SheenRoughness = std::clamp(sheenRoughness, 0.0f, 1.0f);
        }

        float transmission = 0.0f;
        if (material->Get(AI_MATKEY_TRANSMISSION_FACTOR, transmission) == AI_SUCCESS) {
            pbrMat.Transmission = std::clamp(transmission, 0.0f, 1.0f);
        }
        if (pbrMat.Transmission > 0.0f) modelHasTransmission = true;

        // The maps a reflection shows: ray hits look these up in the scene texture array.
        // (Before the default white fallback below, which needs no slot: a hit without a map uses the color factor alone.)
        m_ScenePool.RegisterTexture(pbrMat.BaseColor);
        m_ScenePool.RegisterTexture(pbrMat.MetallicRoughness);
        m_ScenePool.RegisterTexture(pbrMat.Emissive);

        // Enforce fallback to default white if no base color texture was found
        if (!pbrMat.BaseColor) {
            pbrMat.BaseColor = m_pDefaultTextureView;
        }

        if (currentMatHasPBR) {
            modelHasAnyPBR = true;
        }
    }

    pModel->HasPBRProperties = modelHasAnyPBR;
    pModel->HasTransparency = modelHasTransparency;
    pModel->HasAlphaGeometry = modelHasAlphaGeometry;
    pModel->HasTransmission = modelHasTransmission;
}

void ModelManager::ProcessMeshes(const aiScene* pScene, Model* pModel, std::vector<Vertex>& outVertices, std::vector<Uint32>& outIndices) {
    for (unsigned int i = 0; i < pScene->mNumMeshes; i++) {
        aiMesh* mesh = pScene->mMeshes[i];
        SubMesh submesh{};
        submesh.BaseVertex = static_cast<Uint32>(outVertices.size());
        submesh.IndexOffset = static_cast<Uint32>(outIndices.size());
        submesh.MaterialIndex = mesh->mMaterialIndex;

        // Its name: the one the file gives the mesh, else its material's
        submesh.Name = mesh->mName.C_Str();
        if (submesh.Name.empty() && mesh->mMaterialIndex < pScene->mNumMaterials) {
            aiString materialName;
            if (pScene->mMaterials[mesh->mMaterialIndex]->Get(AI_MATKEY_NAME, materialName) == AI_SUCCESS) {
                submesh.Name = materialName.C_Str();
            }
        }

        // Process Vertices
        for (unsigned int j = 0; j < mesh->mNumVertices; j++) {
            Vertex v{};
            v.pos = float3(mesh->mVertices[j].x, mesh->mVertices[j].y, mesh->mVertices[j].z);

            submesh.AABBMin = float3(std::min(submesh.AABBMin.x, v.pos.x), std::min(submesh.AABBMin.y, v.pos.y), std::min(submesh.AABBMin.z, v.pos.z));
            submesh.AABBMax = float3(std::max(submesh.AABBMax.x, v.pos.x), std::max(submesh.AABBMax.y, v.pos.y), std::max(submesh.AABBMax.z, v.pos.z));

            // Dynamically calculate AABB limits
            pModel->AABBMin.x = std::min(pModel->AABBMin.x, v.pos.x);
            pModel->AABBMin.y = std::min(pModel->AABBMin.y, v.pos.y);
            pModel->AABBMin.z = std::min(pModel->AABBMin.z, v.pos.z);

            pModel->AABBMax.x = std::max(pModel->AABBMax.x, v.pos.x);
            pModel->AABBMax.y = std::max(pModel->AABBMax.y, v.pos.y);
            pModel->AABBMax.z = std::max(pModel->AABBMax.z, v.pos.z);

            if (mesh->HasNormals()) {
                v.normal = float3(mesh->mNormals[j].x, mesh->mNormals[j].y, mesh->mNormals[j].z);
            }
            if (mesh->HasTangentsAndBitangents()) {
                v.tangent = float3(mesh->mTangents[j].x, mesh->mTangents[j].y, mesh->mTangents[j].z);
                v.bitangent = float3(mesh->mBitangents[j].x, mesh->mBitangents[j].y, mesh->mBitangents[j].z);
            }
            else {
                v.tangent = float3(0.0f, 0.0f, 0.0f);
                v.bitangent = float3(0.0f, 0.0f, 0.0f);
            }

            if (mesh->mTextureCoords[0]) {
                v.uv = float2(mesh->mTextureCoords[0][j].x, mesh->mTextureCoords[0][j].y);
            }
            else {
                v.uv = float2(0.0f, 0.0f);
            }

            outVertices.push_back(v);
        }

        // Process Indices
        for (unsigned int j = 0; j < mesh->mNumFaces; j++) {
            aiFace face = mesh->mFaces[j];
            for (unsigned int k = 0; k < face.mNumIndices; k++) {
                outIndices.push_back(face.mIndices[k] + submesh.BaseVertex);
            }
        }

        submesh.IndexCount = static_cast<Uint32>(outIndices.size()) - submesh.IndexOffset;
        pModel->SubMeshes.push_back(submesh);
    }
}

void ModelManager::CreateHardwareBuffers(Model* pModel, const std::vector<Vertex>& vertices, const std::vector<Uint32>& indices,
    const std::vector<AnimeVertexData>& animeData) {
    // Generate Staged Vertex Buffer
    BufferDesc VertBuffDesc{};
    VertBuffDesc.Name = "Model Vertex Buffer";
    VertBuffDesc.Usage = USAGE_IMMUTABLE;
    VertBuffDesc.BindFlags = BIND_VERTEX_BUFFER;
    if (m_isRayTracingEnabled) {
        VertBuffDesc.BindFlags |= BIND_RAY_TRACING;
    }
    VertBuffDesc.Size = vertices.size() * sizeof(Vertex);

    BufferData VBData{};
    VBData.pData = vertices.data();
    VBData.DataSize = VertBuffDesc.Size;
    m_pDevice->CreateBuffer(VertBuffDesc, &VBData, &pModel->pVertexBuffer);

    // Generate Staged Index Buffer
    BufferDesc IndBuffDesc{};
    IndBuffDesc.Name = "Model Index Buffer";
    IndBuffDesc.Usage = USAGE_IMMUTABLE;
    IndBuffDesc.BindFlags = BIND_INDEX_BUFFER;
    if (m_isRayTracingEnabled) {
        IndBuffDesc.BindFlags |= BIND_RAY_TRACING;
    }
    IndBuffDesc.Size = indices.size() * sizeof(Uint32);

    BufferData IBData{};
    IBData.pData = indices.data();
    IBData.DataSize = IndBuffDesc.Size;
    m_pDevice->CreateBuffer(IndBuffDesc, &IBData, &pModel->pIndexBuffer);

    // Smooth normals and curvature for the Anime renderer's second vertex stream
    if (!vertices.empty()) {
        BufferDesc AnimeBuffDesc{};
        AnimeBuffDesc.Name = "Model Anime Vertex Buffer";
        AnimeBuffDesc.Usage = USAGE_IMMUTABLE;
        AnimeBuffDesc.BindFlags = BIND_VERTEX_BUFFER;
        AnimeBuffDesc.Size = animeData.size() * sizeof(AnimeVertexData);

        BufferData AnimeBuffData{};
        AnimeBuffData.pData = animeData.data();
        AnimeBuffData.DataSize = AnimeBuffDesc.Size;
        m_pDevice->CreateBuffer(AnimeBuffDesc, &AnimeBuffData, &pModel->pAnimeVertexBuffer);
    }

    // A copy for ray hits, which can land on any model and so can't use per-model buffers
    m_ScenePool.AddModel(*pModel, vertices, indices);
}

void ModelManager::BuildBLAS(Model* pModel) {
    // Early exit if ray tracing is not enabled or if objects are uninitialized
    if (!m_isRayTracingEnabled || !pModel || !m_pDevice || !pContext) {
        return;
    }

    // Ensure buffers exist and BLAS has not already been built
    if (!pModel->pVertexBuffer || !pModel->pIndexBuffer || pModel->pBLAS) {
        return;
    }

    // Dynamically query sizes directly from the hardware buffers
    Uint32 vertexCount = static_cast<Uint32>(pModel->pVertexBuffer->GetDesc().Size / sizeof(Vertex));

    // One geometry per submesh, so a ray hit can tell which submesh (and so which material) it landed on.
    // All of them share the model's vertex and index buffers; each covers its own range of the index buffer.
    pModel->BLASSubmeshes.clear();
    for (Uint32 i = 0; i < pModel->SubMeshes.size(); ++i) {
        // A geometry must have at least one triangle
        if (pModel->SubMeshes[i].IndexCount >= 3) pModel->BLASSubmeshes.push_back(i);
    }
    if (pModel->BLASSubmeshes.empty())
        return;

    const Uint32 geometryCount = static_cast<Uint32>(pModel->BLASSubmeshes.size());

    // The descriptions only point at their names, so the strings must outlive CreateBLAS and BuildBLAS
    std::vector<std::string> geometryNames(geometryCount);
    for (Uint32 g = 0; g < geometryCount; ++g) {
        geometryNames[g] = "Submesh_" + std::to_string(pModel->BLASSubmeshes[g]);
    }

    // 1. Describe Acceleration Structure
    std::vector<BLASTriangleDesc> TriangleDescs(geometryCount);
    for (Uint32 g = 0; g < geometryCount; ++g) {
        const SubMesh& submesh = pModel->SubMeshes[pModel->BLASSubmeshes[g]];

        BLASTriangleDesc& TriangleDesc = TriangleDescs[g];
        TriangleDesc.GeometryName = geometryNames[g].c_str();
        TriangleDesc.MaxVertexCount = vertexCount;
        TriangleDesc.VertexValueType = VT_FLOAT32;
        TriangleDesc.VertexComponentCount = 3;
        TriangleDesc.MaxPrimitiveCount = submesh.IndexCount / 3;
        TriangleDesc.IndexType = VT_UINT32;
    }

    BottomLevelASDesc ASDesc{};
    ASDesc.Name = "Model BLAS";
    ASDesc.Flags = RAYTRACING_BUILD_AS_PREFER_FAST_TRACE;
    ASDesc.pTriangles = TriangleDescs.data();
    ASDesc.TriangleCount = geometryCount;

    m_pDevice->CreateBLAS(ASDesc, &pModel->pBLAS);

    if (!pModel->pBLAS)
        return;

    // 2. Query Scratch Size & Allocate Scratch Buffer
    ScratchBufferSizes ScratchSizes = pModel->pBLAS->GetScratchBufferSizes();

    BufferDesc ScratchBuffDesc{};
    ScratchBuffDesc.Name = "BLAS Build Scratch Buffer";
    ScratchBuffDesc.Size = ScratchSizes.Build;
    ScratchBuffDesc.Usage = USAGE_DEFAULT;
    ScratchBuffDesc.BindFlags = BIND_RAY_TRACING;

    RefCntAutoPtr<IBuffer> pScratchBuffer;
    m_pDevice->CreateBuffer(ScratchBuffDesc, nullptr, &pScratchBuffer);

    // 3. Build BLAS on GPU. The order here is the geometry index a ray hit reports, so it must match BLASSubmeshes.
    std::vector<BLASBuildTriangleData> TriData(geometryCount);
    for (Uint32 g = 0; g < geometryCount; ++g) {
        const SubMesh& submesh = pModel->SubMeshes[pModel->BLASSubmeshes[g]];

        BLASBuildTriangleData& Tri = TriData[g];
        Tri.GeometryName = geometryNames[g].c_str();
        Tri.pVertexBuffer = pModel->pVertexBuffer;
        Tri.VertexStride = sizeof(Vertex);
        Tri.VertexOffset = 0;
        Tri.VertexCount = vertexCount;
        Tri.VertexValueType = VT_FLOAT32;
        Tri.VertexComponentCount = 3;
        Tri.pIndexBuffer = pModel->pIndexBuffer;
        Tri.IndexType = VT_UINT32;
        // Indices already count from the model's first vertex, so only the start in the index buffer differs
        Tri.IndexOffset = static_cast<Uint64>(submesh.IndexOffset) * sizeof(Uint32);
        Tri.PrimitiveCount = submesh.IndexCount / 3;

        // Flagged opaque, a hit is final without the shader being asked. Cutouts and glass are left for rays to test
        // (rt_scene.hlsli), which costs more, so only they go without the flag. A material that lets light through is glass
        // to rays too (while the project has transmission on; with it off the record is plain and the ray hits it as a solid).
        const bool opaque = submesh.MaterialIndex >= pModel->PBRMaterials.size()
            || (pModel->PBRMaterials[submesh.MaterialIndex].AlphaMode == MaterialAlphaMode::Opaque
                && pModel->PBRMaterials[submesh.MaterialIndex].Transmission <= 0.0f);
        // A triangle can be reported more than once; for glass that would tint a shadow twice
        Tri.Flags = opaque ? RAYTRACING_GEOMETRY_FLAG_OPAQUE : RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANY_HIT_INVOCATION;
    }

    BuildBLASAttribs BuildAttribs{};
    BuildAttribs.pBLAS = pModel->pBLAS;
    BuildAttribs.pTriangleData = TriData.data();
    BuildAttribs.TriangleDataCount = geometryCount;
    BuildAttribs.pScratchBuffer = pScratchBuffer;

    // Transition the buffers so Vulkan can safely read/write during the BLAS build
    BuildAttribs.BLASTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
    BuildAttribs.GeometryTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
    BuildAttribs.ScratchBufferTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;

    pContext->BuildBLAS(BuildAttribs);
}

void ModelManager::ClearCache() {
    m_PrefetchedModels.clear();
    {
        std::lock_guard lock(m_TextureRequestMutex);
        m_TextureRequests.clear();
    }
    m_ModelCache.clear();
    m_TextureCache.clear();
    m_ScenePool.Clear();
}