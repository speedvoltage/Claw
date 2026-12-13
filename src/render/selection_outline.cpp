#include "selection_outline.h"

#include <stdexcept>

namespace pble
{
    std::unique_ptr<CSelectionOutline> CSelectionOutline::Create( QRhi &Device, QSize Size, QRhiRenderPassDescriptor *pScenePass,
                                                                  QRhiSampler *pSampler, const QShader &Vertex, const QShader &Fragment )
    {
        auto pResult = std::make_unique<CSelectionOutline>();
        auto &pMask = pResult->m_pMask;
        pMask.reset( Device.newTexture( QRhiTexture::RGBA8, Size, 1, QRhiTexture::RenderTarget ) );

        if ( !pMask->create() )
            throw std::runtime_error( "Could not allocate the selection mask." );

        auto &pTarget = pResult->m_pTarget;
        pTarget.reset( Device.newTextureRenderTarget( QRhiTextureRenderTargetDescription( QRhiColorAttachment( pMask.get() ) ) ) );
        pResult->m_pPass.reset( pTarget->newCompatibleRenderPassDescriptor() );
        pTarget->setRenderPassDescriptor( pResult->m_pPass.get() );

        if ( !pTarget->create() )
            throw std::runtime_error( "Could not create the selection mask target." );

        auto &pBindings = pResult->m_pBindings;
        pBindings.reset( Device.newShaderResourceBindings() );
        pBindings->setBindings( { QRhiShaderResourceBinding::sampledTexture( 0, QRhiShaderResourceBinding::FragmentStage,
                                                                             pMask.get(), pSampler ) } );

        if ( !pBindings->create() )
            throw std::runtime_error( "Could not bind the selection mask." );

        auto &pPipeline = pResult->m_pPipeline;
        pPipeline.reset( Device.newGraphicsPipeline() );
        pPipeline->setShaderStages( { { QRhiShaderStage::Vertex, Vertex }, { QRhiShaderStage::Fragment, Fragment } } );
        pPipeline->setShaderResourceBindings( pBindings.get() );
        pPipeline->setRenderPassDescriptor( pScenePass );

        if ( !pPipeline->create() )
            throw std::runtime_error( "Could not create the selection outline pipeline." );

        return pResult;
    }

    void CSelectionOutline::Composite( QRhiCommandBuffer &Commands, const QRhiViewport &Viewport ) const
    {
        Commands.setGraphicsPipeline( m_pPipeline.get() );
        Commands.setViewport( Viewport );
        Commands.setShaderResources( m_pBindings.get() );
        Commands.draw( 3 );
    }
}
