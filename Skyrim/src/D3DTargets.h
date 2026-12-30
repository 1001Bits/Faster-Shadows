// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace fss::d3d {

// The 2D texture and subresource the output merger currently writes depth to.
// The returned pointer is not owned; the engine keeps the texture alive.
inline REX::W32::ID3D11Texture2D* CurrentDepthTarget(REX::W32::ID3D11DeviceContext* context, std::uint32_t& subresource) noexcept
{
    namespace w32 = REX::W32;

    if (!context) {
        return nullptr;
    }

    w32::ID3D11DepthStencilView* view = nullptr;
    context->OMGetRenderTargets(0, nullptr, &view);
    if (!view) {
        return nullptr;
    }

    w32::D3D11_DEPTH_STENCIL_VIEW_DESC viewDesc{};
    view->GetDesc(&viewDesc);

    // These two view dimensions can only be created on a 2D texture.
    w32::ID3D11Resource* resource = nullptr;
    if (viewDesc.viewDimension == w32::D3D11_DSV_DIMENSION_TEXTURE2D ||
        viewDesc.viewDimension == w32::D3D11_DSV_DIMENSION_TEXTURE2DARRAY) {
        view->GetResource(&resource);
    }
    view->Release();
    if (!resource) {
        return nullptr;
    }

    auto* texture = static_cast<w32::ID3D11Texture2D*>(resource);
    w32::D3D11_TEXTURE2D_DESC textureDesc{};
    texture->GetDesc(&textureDesc);
    resource->Release();

    if (textureDesc.sampleDesc.count != 1) {
        return nullptr;
    }

    std::uint32_t result = 0;
    if (viewDesc.viewDimension == w32::D3D11_DSV_DIMENSION_TEXTURE2D) {
        result = viewDesc.texture2D.mipSlice;
    } else {
        const auto& slices = viewDesc.texture2DArray;
        if (slices.arraySize != 1 || slices.firstArraySlice >= textureDesc.arraySize) {
            return nullptr;
        }
        result = slices.mipSlice + slices.firstArraySlice * textureDesc.mipLevels;
    }

    subresource = result;
    return texture;
}

// Copies a whole subresource while either resource may be bound as an output-merger target.
inline void CopyWhileUnbound(REX::W32::ID3D11DeviceContext* context, REX::W32::ID3D11Resource* destination,
    std::uint32_t destinationSubresource, REX::W32::ID3D11Resource* source, std::uint32_t sourceSubresource) noexcept
{
    namespace w32 = REX::W32;

    if (!context || !destination || !source) {
        return;
    }

    constexpr std::uint32_t slotCount = 8;
    w32::ID3D11RenderTargetView* targets[slotCount]{};
    w32::ID3D11DepthStencilView* depth = nullptr;
    context->OMGetRenderTargets(slotCount, targets, &depth);

    // Trailing empty slots are not rebound.
    std::uint32_t boundCount = 0;
    for (std::uint32_t i = 0; i < slotCount; ++i) {
        if (targets[i]) {
            boundCount = i + 1;
        }
    }

    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CopySubresourceRegion(destination, destinationSubresource, 0, 0, 0, source, sourceSubresource, nullptr);
    context->OMSetRenderTargets(boundCount, targets, depth);

    for (auto* target : targets) {
        if (target) {
            target->Release();
        }
    }
    if (depth) {
        depth->Release();
    }
}

}  // namespace fss::d3d
