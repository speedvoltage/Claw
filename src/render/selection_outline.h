#pragma once

#include <rhi/qrhi.h>

#include <memory>

namespace pble
{
    class CSelectionOutline
    {
    public:
        static std::unique_ptr<CSelectionOutline> Create( QRhi &Device, QSize Size, QRhiRenderPassDescriptor *pScenePass,
                                                          QRhiSampler *pSampler, const QShader &CompositeVertex, const QShader &CompositeFragment );

        QRhiTextureRenderTarget *Target() const
        {
            return m_pTarget.get();
        }

        QRhiRenderPassDescriptor *Pass() const
        {
            return m_pPass.get();
        }

        void Composite( QRhiCommandBuffer &Commands, const QRhiViewport &Viewport ) const;

    private:
        std::unique_ptr<QRhiTexture> m_pMask;
        std::unique_ptr<QRhiRenderPassDescriptor> m_pPass;
        std::unique_ptr<QRhiTextureRenderTarget> m_pTarget;
        std::unique_ptr<QRhiShaderResourceBindings> m_pBindings;
        std::unique_ptr<QRhiGraphicsPipeline> m_pPipeline;
    };
}
