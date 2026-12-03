#pragma once

// The runtime's notices and panels over the game (ui/notices.h, ui/panels.h): each frame presented, the cards to show are
// drawn over the game's picture, in the window and in frame dumps, after the display's gamma ramp, blended by their
// premultiplied alpha: the panels' first, in their order, then the notice's.
#include "gpu/d3d12/device.h"
#include "gpu/d3d12/resources.h"
#include "ui/notices.h"

#include <deque>
#include <memory>
#include <vector>

namespace gpu::d3d12
{
    class Overlay
    {
    public:
        bool Initialize(Device& device, DescriptorHeap& views);

        // Before the frame's present pass, once a frame presented: takes the panels and the notice to show
        // (ui::panels::Next, ui::notices::Next) for a frame shown at most `pixelHeight` pixels high, and uploads their
        // cards when they're new. `frame`: the frame's number.
        void Prepare(ID3D12GraphicsCommandList* list, UploadAllocator& upload, uint64_t frame, uint32_t pixelHeight);
        // Draws them over the game's picture, which covers `viewport` of the bound render target (R8G8B8A8_UNORM), if
        // there are any to show this frame. The list has the shader-visible heap bound.
        void Draw(ID3D12GraphicsCommandList* list, const D3D12_VIEWPORT& viewport) const;

    private:
        // A card shown, its texture and view, and this frame's opacity.
        struct Layer
        {
            std::shared_ptr<const ui::notices::Card> card;
            ComPtr<ID3D12Resource> texture;
            uint32_t view = UINT32_MAX;
            float opacity = 0;
        };
        // Shows `card` in `layer`: its texture made and uploaded if it's a card the layer doesn't show already, the old
        // one retired.
        void Take(Layer& layer, std::shared_ptr<const ui::notices::Card> card, ID3D12GraphicsCommandList* list, UploadAllocator& upload, uint64_t frame);
        void DrawLayer(ID3D12GraphicsCommandList* list, const D3D12_VIEWPORT& viewport, const Layer& layer) const;

        Device* m_device = nullptr;
        DescriptorHeap* m_views = nullptr;
        ComPtr<ID3D12RootSignature> m_rootSignature;
        ComPtr<ID3D12PipelineState> m_pipeline;
        Layer m_notice;
        // The panels' layers, bottom to top (none unless a panel is up), and their frames this frame.
        std::vector<Layer> m_panels;
        std::vector<ui::notices::Frame> m_panelFrames;
        // Textures and views of cards no longer shown, kept until the GPU is done with the frames that drew them.
        struct Retired
        {
            uint64_t frame;
            ComPtr<ID3D12Resource> texture;
            uint32_t view;
        };
        std::deque<Retired> m_retired;
    };
}
