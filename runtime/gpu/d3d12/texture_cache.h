#pragma once

// Host textures for guest texture fetch constants: 2D (1D as 2D) and cube textures with their mip
// levels. Textures are untiled on the GPU from the shared memory buffer (so render-to-texture results
// from resolves are seen without CPU readback) and are reloaded when the guest memory they cover
// changes. With resolution scaling, textures resolves wrote load from their scaled copies instead, at the
// render targets' scale. Fetches that read a texture's components as signed view it through its format's SNORM
// version. SRVs and samplers live in persistent slots of the shader-visible heaps, which shaders index bindlessly.
#include "gpu/d3d12/resources.h"
#include "gpu/d3d12/scaled_resolves.h"
#include "gpu/d3d12/shared_memory.h"
#include "gpu/shader/shader.h"
#include "gpu/xenos.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace gpu::d3d12
{
    class TextureCache
    {
    public:
        bool Initialize(ID3D12Device* device, DescriptorHeap& views, DescriptorHeap& samplers, SharedMemory& sharedMemory,
            ScaledResolves& scaledResolves);

        // Persistent SRV index for the texture `fetch` describes, as a view of the dimension the
        // shader declared (ucode dimension). Unsupported textures get a null view. `scale`, if given, receives the
        // texture's host texels per guest texel (above 1 for one loaded from scaled resolve copies).
        uint32_t GetSrv(ID3D12GraphicsCommandList* list, UploadAllocator& upload, const xenos::TextureFetch& fetch, uint32_t shaderDimension,
            uint32_t* scale = nullptr);
        // Persistent sampler index for a sampler binding.
        uint32_t GetSampler(const xenos::TextureFetch& fetch, const shader::SamplerBinding& binding);

        uint32_t NullSrv(uint32_t shaderDimension) const;
        // Drops the textures loaded from scaled resolve copies, e.g. for another resolution scale (with the GPU idle).
        void DropScaled();

        // Sharper 2D (gpu/sharp2d.h): textures made on the GPU from the game's 2D textures, for drawing them sharper
        // above the guest's resolution, and made again when those change.
        enum class Derived : uint32_t
        {
            // A coverage atlas (k_8): a distance field of it (R8), kDistanceFieldFactor times its size in each direction,
            // 0.5 at the outline, kDistanceFieldSpread texels of the atlas from it at 0 and 1. The outline is where a
            // smooth (cubic B-spline) upsampling of the coverage crosses a half, and the distance is to first order: the
            // coverage's difference from a half over its gradient's length, which is exact for straight edges and
            // accurate near the outline, all that drawing reads.
            kDistanceField,
            // Color art (k_8_8_8_8) upscaled `factor` times (R8G8B8A8, its fetch's view of it made the texture's): xBR
            // level 2's edge rules, antialiased at the made texels' size, over a bilinear blend of only the art's like
            // colors, in premultiplied alpha, its transparent texels given the color of the opaque art beside them.
            kUpscaled,
            // 8-bit indices (k_8) looked up in a palette (k_8_8_8_8, one row of 256: index i its texel i, as the palette's
            // fetch views it), then upscaled as color art is.
            kPaletted,
        };
        static constexpr uint32_t kDistanceFieldFactor = 4;
        static constexpr float kDistanceFieldSpread = 1.5f;
        // Upscaled art is at most this large in each direction, and has at most this many texels unless that would make it
        // smaller than the resolution scale (GetDerivedSrv).
        static constexpr uint32_t kMaxUpscaledSize = 4096;
        static constexpr uint32_t kMaxUpscaledTexels = 4u << 20;
        // The persistent SRV of the texture of that kind made from the one `fetch` describes (kPaletted: with the
        // palette `palette` describes; upscaled for the resolution scale `factor`), viewed as the fetch views its
        // texture, or UINT32_MAX if there's none, and the draw keeps the game's: textures of other formats, with mips, 3D
        // or cube, or that resolves wrote all of (which are at the resolution scale already), coverage atlases whose edges
        // aren't sharp (glows, gradients), which a distance field would harden, and art remade too often to be worth it
        // (that changes nearly every frame). Color art that resolves wrote only some pages of is loaded at the resolution
        // scale instead (Acquire's partlyScaled). Records the work that makes it when it's new or stale (the textures
        // it's made from changed, a palette too), outside render passes as loads are.
        uint32_t GetDerivedSrv(ID3D12GraphicsCommandList* list, UploadAllocator& upload, Derived kind, const xenos::TextureFetch& fetch,
            const xenos::TextureFetch* palette = nullptr, uint32_t factor = 1);
        // Drops the upscaled art, made for another resolution scale (with the GPU idle).
        void DropUpscaled();
        // The compute shaders that make derived textures (shared with the tests): their root signature (these constants,
        // then a table of the source's view, the palette's and the destination's), and a pipeline for a kind (both
        // upscales share one).
        struct DeriveConstants
        {
            uint32_t width, height; // the source's texels
            uint32_t factor;        // made texels per source texel in each direction
            float spread;           // distance fields: source texels from the outline at 0 and 1
            uint32_t wrapX, wrapY;  // the fetch wraps (1) or clamps (0)
            uint32_t paletted;      // the source holds indices into the palette
            uint32_t paletteWidth;
        };
        static ComPtr<ID3D12RootSignature> CreateDeriveRootSignature(ID3D12Device* device);
        static ComPtr<ID3D12PipelineState> CreateDerivePipeline(ID3D12Device* device, ID3D12RootSignature* rootSignature, Derived kind);
        // At the start of each frame (`frame` its number, `slot` its frame in flight), once the GPU has finished the frame
        // kFramesInFlight before: frees the derived textures dropped by then, drops those least recently used beyond
        // derivedBudget, and logs the GPU time that frame's derived textures took to make.
        void BeginFrame(uint64_t frame, uint32_t slot);
        // Before the frame's command list closes: its derived textures' timestamps into the readback buffer.
        void EndFrame(ID3D12GraphicsCommandList* list);
        // Times the work making derived textures with timestamps of this frequency (the queue's).
        void InitializeTimings(uint64_t frequency);
        uint64_t derivedBudget = 64ull << 20; // bytes of derived textures kept

        // Anisotropic filtering for linearly minified textures (settings::Graphics; 1: as the guest asks).
        uint32_t anisotropy = 1;
        // Buffers decay to COMMON when a command list finishes executing: call before recording the next.
        void BeginCommandList() { m_stagingState = D3D12_RESOURCE_STATE_COMMON; }
        uint32_t DefaultSampler() const { return m_defaultSampler; }

        uint64_t loads = 0; // statistics

        // Called before a texture load records its work, which must be outside render passes.
        std::function<void()> beforeLoad;
        // Debugging: called after a texture load requested its guest memory range.
        std::function<void(uint32_t base, uint32_t size)> afterLoadRequest;

    private:
        struct Key
        {
            uint32_t base, format, endian, tiled, pitch, width, height, dimension, packed, mipAddress, levels;
            uint32_t scale; // 1, or the resolution scale for a texture loaded from scaled resolve copies
            uint32_t partly; // loaded at the scale though resolves wrote it only in part (Acquire's partlyScaled)
            bool operator==(const Key&) const = default;
        };
        struct KeyHash
        {
            size_t operator()(const Key& key) const;
        };
        struct Texture
        {
            Key key{};
            ComPtr<ID3D12Resource> resource;
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
            xenos::TextureLayout layout; // where the levels are in guest memory
            uint64_t version = UINT64_MAX;
            std::unordered_map<uint32_t, uint32_t> srvs; // by swizzle, and bit 12 for the SNORM view
        };

        Texture* CreateTexture(const Key& key);
        void Load(ID3D12GraphicsCommandList* list, UploadAllocator& upload, Texture& texture);
        // Sum of the guest memory versions of the texture's levels.
        static uint64_t Version(const Texture& texture);
        // The current texture for `fetch`, loaded if it's new or stale (scale: as GetSrv's), or nullptr if unsupported.
        // `partlyScaled`: a texture of which resolves wrote only some pages is loaded at the scale too, those pages from
        // their scaled copies and the rest from guest memory, each texel repeated (sharper 2D's color art).
        Texture* Acquire(ID3D12GraphicsCommandList* list, UploadAllocator& upload, const xenos::TextureFetch& fetch, uint32_t shaderDimension,
            uint32_t* scale, bool partlyScaled = false);
        // An SRV of `resource` (of the texture `key` describes) as `fetch` views it: its format, signed or not, and its swizzle.
        uint32_t CreateView(ID3D12Resource* resource, const Key& key, const xenos::TextureFetch& fetch, bool cube,
            std::unordered_map<uint32_t, uint32_t>& views);
        // The description of that view (`levels` of them), and the key it's kept by in Texture::srvs.
        static D3D12_SHADER_RESOURCE_VIEW_DESC ViewDescription(const Key& key, const xenos::TextureFetch& fetch, bool cube, uint32_t levels,
            uint32_t& viewKey);

        // Derived textures (GetDerivedSrv), by kind, the textures they're made from, their factor, the view of the art
        // they hold (the swizzle of the color art's fetch, or the palette's) and the fetch's wrapping (1: x, 2: y), by
        // which their edges are made (MakeDerived).
        struct DerivedKey
        {
            Key source{}, palette{};
            uint32_t kind = 0, factor = 0, view = 0, wrap = 0;
            bool operator==(const DerivedKey&) const = default;
        };
        struct DerivedKeyHash
        {
            size_t operator()(const DerivedKey& key) const;
        };
        struct DerivedTexture
        {
            ComPtr<ID3D12Resource> resource;
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            uint32_t width = 0, height = 0;
            uint64_t bytes = 0;
            uint64_t sourceVersion = UINT64_MAX; // the source's version it was made from (Texture::version)
            uint64_t paletteVersion = 0;         // and the palette's
            uint64_t lastUsed = 0;               // frame
            bool rejected = false;               // the source can't be made into one (a coverage atlas without sharp edges)
            // Made too often (more than kRemakeLimit times in kRemakeWindow frames): drawn as the game draws it until then.
            uint64_t windowStart = 0, restUntil = 0;
            uint32_t makes = 0;
            std::unordered_map<uint32_t, uint32_t> srvs; // as Texture::srvs
        };
        // Records the work making `derived` from `source`; false if it couldn't (no descriptors left this frame).
        bool MakeDerived(ID3D12GraphicsCommandList* list, Derived kind, DerivedTexture& derived, const Texture& source, const Texture* palette,
            const xenos::TextureFetch& fetch, const xenos::TextureFetch* paletteFetch);
        static constexpr uint32_t kRemakeLimit = 30, kRemakeWindow = 60, kRemakeRest = 600;
        // Whether a coverage atlas's edges are sharp, as glyphs' are (GetDerivedSrv), from guest memory.
        static bool SharpEdged(const Texture& texture, float& sharpShare);
        void Retire(DerivedTexture& derived);

        std::unordered_map<DerivedKey, std::unique_ptr<DerivedTexture>, DerivedKeyHash> m_derived;
        uint64_t m_derivedBytes = 0;
        uint64_t m_frameNumber = 0;
        // Dropped derived textures and their views, freed once the frames that may use them have finished.
        struct Retired
        {
            ComPtr<ID3D12Resource> resource;
            std::vector<uint32_t> srvs;
            uint64_t frame = 0;
        };
        std::vector<Retired> m_retired;
        // The GPU time each derived texture took to make, by timestamps around its work: what was made and how long its
        // recording took, per frame in flight, logged when the frame is done.
        static constexpr uint32_t kTimedPerFrame = 32;
        struct Timing
        {
            std::string what;
            double recordMs = 0.0;
        };
        ComPtr<ID3D12QueryHeap> m_timingQueries;
        ComPtr<ID3D12Resource> m_timingReadback;
        uint64_t m_timingFrequency = 0;
        uint32_t m_slot = 0;
        std::vector<Timing> m_timings[kFramesInFlight];
        // Logs what was made (and when timed, how long it took); log lines beyond the first hundred are left out.
        void LogDerived(const std::string& what, double recordMs, double gpuMs);
        uint32_t m_derivedLogged = 0;
        ComPtr<ID3D12RootSignature> m_deriveRootSignature;
        ComPtr<ID3D12PipelineState> m_distanceFieldPipeline, m_upscalePipeline;

        ID3D12Device* m_device = nullptr;
        DescriptorHeap* m_views = nullptr;
        DescriptorHeap* m_samplers = nullptr;
        SharedMemory* m_sharedMemory = nullptr;
        ScaledResolves* m_scaledResolves = nullptr;

        std::unordered_map<Key, std::unique_ptr<Texture>, KeyHash> m_textures;
        std::unordered_map<uint64_t, uint32_t> m_samplerSlots; // by D3D12_SAMPLER_DESC hash
        uint32_t m_nullSrvs[4] = {};
        uint32_t m_defaultSampler = 0;

        ComPtr<ID3D12RootSignature> m_untileRootSignature;
        ComPtr<ID3D12PipelineState> m_untilePipeline;
        ComPtr<ID3D12RootSignature> m_scaledUntileRootSignature;
        ComPtr<ID3D12PipelineState> m_scaledUntilePipeline;
        ComPtr<ID3D12RootSignature> m_partlyScaledUntileRootSignature;
        ComPtr<ID3D12PipelineState> m_partlyScaledUntilePipeline;
        ComPtr<ID3D12Resource> m_staging; // untiled data before the copies into the texture
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> m_footprints;
        uint64_t m_stagingSize = 0;
        D3D12_RESOURCE_STATES m_stagingState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        // Outgrown staging buffers, kept alive because recorded (or executing) work may still use them.
        std::vector<ComPtr<ID3D12Resource>> m_retiredStaging;
    };
}
