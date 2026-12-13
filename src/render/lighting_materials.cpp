#include "lighting_materials.h"

#include <QCoreApplication>
#include <QThreadPool>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace pble
{
    namespace
    {
        QImage FilteredPalette( const QImage &Image, bool bKeyed, const LightGamma_t &Settings, const std::function<bool()> &fnCanceled )
        {
            const auto SourceValue = Image.convertToFormat( QImage::Format_RGBA8888 );
            auto ResultValue = SourceValue.copy();

            if ( SourceValue.isNull() || ResultValue.isNull() )
                return {};

            std::array<uchar, 256> PaletteValue{};

            for ( int iLoopIndex = 0; iLoopIndex < 256; ++iLoopIndex )
            {
                const auto iChannel = int( std::floor( 255 * std::pow( iLoopIndex / 255.0, Settings.dblTexture / Settings.dblGamma ) + 1e-6 ) );

                if ( Settings.bClassicPreview || ( bKeyed && Settings.Engine == GameEngine::Xash3D ) )
                    PaletteValue[iLoopIndex] = uchar( iLoopIndex );
                else
                    PaletteValue[iLoopIndex] = uchar( !bKeyed && Settings.Engine == GameEngine::GoldSrc ? iChannel | ( iChannel >> 6 ) : iChannel );
            }

            for ( int iY = 0; iY < SourceValue.height(); ++iY )
            {
                if ( fnCanceled() )
                    return {};

                const auto *pIn = SourceValue.constScanLine( iY );
                auto *pOut = ResultValue.scanLine( iY );

                for ( int iX = 0; iX < SourceValue.width(); ++iX, pIn += 4, pOut += 4 )
                {
                    if ( !bKeyed || pIn[3] != 0 )
                    {
                        for ( int iC = 0; iC < 3; ++iC )
                            pOut[iC] = PaletteValue[pIn[iC]];

                        continue;
                    }

                    std::array<int, 3> Sum{};
                    int nCount = 0;

                    for ( int iDy = -1; iDy <= 1; ++iDy )
                    {
                        const auto *pRow = SourceValue.constScanLine( ( iY + iDy + SourceValue.height() ) % SourceValue.height() );

                        for ( int iDx = -1; iDx <= 1; ++iDx )
                        {
                            const auto *pNeighbor = pRow + 4 * ( ( iX + iDx + SourceValue.width() ) % SourceValue.width() );

                            if ( !pNeighbor[3] )
                                continue;

                            for ( int iC = 0; iC < 3; ++iC )
                                Sum[iC] += PaletteValue[pNeighbor[iC]];

                            ++nCount;
                        }
                    }

                    for ( int iC = 0; iC < 3; ++iC )
                        pOut[iC] = uchar( Sum[iC] / std::max( 1, nCount ) );
                }
            }

            return ResultValue;
        }

        QThreadPool &MaterialWorkers()
        {
            class CPool final : public QThreadPool
            {
            public:
                CPool()
                {
                    setMaxThreadCount( 2 );
                    setThreadPriority( QThread::LowPriority );
                }
            };

            static CPool Pool;

            return Pool;
        }

        std::shared_ptr<const CLightingMaterials::Pyramid> MaterialPyramid( const QImage &SourceValue, bool bKeyed,
                                                                            const LightGamma_t &Settings, const std::function<bool()> &fnCanceled )
        {
            auto Base = FilteredPalette( SourceValue, bKeyed, Settings, fnCanceled );

            if ( Base.isNull() )
                return {};

            auto pLevels = std::make_shared<CLightingMaterials::Pyramid>();
            pLevels->push_back( std::move( Base ) );
            const bool bRectangularStock = Settings.Engine == GameEngine::GoldSrc &&
                                           ( SourceValue.width() != SourceValue.height() || !std::has_single_bit( unsigned( SourceValue.width() ) ) );
            QImage StockBuffer;

            if ( bRectangularStock )
            {
                StockBuffer = pLevels->front().copy();

                if ( StockBuffer.isNull() )
                    return {};
            }

            while ( pLevels->back().width() > 1 || pLevels->back().height() > 1 )
            {
                const auto &Input = pLevels->back();
                const int nWidth = std::max( 1, Input.width() / 2 );
                const int nHeight = std::max( 1, Input.height() / 2 );
                QImage Output( nWidth, nHeight, QImage::Format_RGBA8888 );

                if ( Output.isNull() )
                    return {};

                if ( bRectangularStock )
                {
                    const qsizetype iExtent = Input.width();
                    const qsizetype iWindows = ( iExtent + 1 ) / 2;
                    const qsizetype nCapacity = StockBuffer.sizeInBytes() / 4;
                    auto *pBuffer = StockBuffer.bits();
                    qsizetype iTarget = 0;

                    for ( int iY = 0; iY < Input.height() / 2; ++iY )
                    {
                        if ( fnCanceled() )
                            return {};

                        for ( qsizetype iX = 0; iX < iWindows; ++iX, ++iTarget )
                        {
                            const qsizetype iP = iY * ( iExtent + 2 * iWindows ) + 2 * iX;
                            const auto fnChannel = [&]( qsizetype iLoopIndex, int iC )
                            {
                                return pBuffer[4 * std::min( iLoopIndex, nCapacity - 1 ) + iC];
                            };

                            for ( int iC = 0; iC < 4; ++iC )
                                pBuffer[4 * iTarget + iC] = uchar( ( fnChannel( iP, iC ) + fnChannel( iP + 1, iC ) + fnChannel( iP + iExtent, iC ) + fnChannel( iP + iExtent + 1, iC ) ) / 4 );
                        }
                    }

                    std::memcpy( Output.bits(), pBuffer, size_t( Output.sizeInBytes() ) );
                    pLevels->push_back( std::move( Output ) );

                    continue;
                }

                for ( int iY = 0; iY < nHeight; ++iY )
                {
                    if ( fnCanceled() )
                        return {};

                    const auto *pTop = Input.constScanLine( 2 * iY );
                    const auto *pBottom = Input.constScanLine( std::min( 2 * iY + 1, Input.height() - 1 ) );
                    auto *pPixel = Output.scanLine( iY );

                    for ( int iX = 0; iX < nWidth; ++iX, pPixel += 4 )
                    {
                        const int iLeft = 8 * iX;
                        const int iRight = 4 * std::min( 2 * iX + 1, Input.width() - 1 );

                        for ( int iC = 0; iC < 4; ++iC )
                            pPixel[iC] = uchar( ( pTop[iLeft + iC] + pTop[iRight + iC] + pBottom[iLeft + iC] + pBottom[iRight + iC] ) / 4 );
                    }
                }

                pLevels->push_back( std::move( Output ) );
            }

            return pLevels;
        }
    }

    std::shared_ptr<const CLightingMaterials::Pyramid> CLightingMaterials::Request( const QString &strName, const QImage &SourceValue,
                                                                                    bool bKeyed, QObject *pViewport, std::function<void()> fnReady )
    {
        if ( SourceValue.isNull() )
            return {};

        const auto iKey = SourceValue.cacheKey();
        QMutexLocker Lock( &m_Mutex );
        auto &Entry = m_Entries[strName];

        if ( Entry.iSourceKey != iKey || Entry.bKeyed != bKeyed )
        {
            Entry.Stop.request_stop();
            Entry.Stop = std::stop_source{};
            Entry.iSourceKey = iKey;
            Entry.bKeyed = bKeyed;
            Entry.PendingValue = SourceValue;
            Entry.pLevels.reset();
        }

        if ( Entry.pLevels )
            return Entry.pLevels;

        Entry.Callbacks[pViewport] = std::move( fnReady );

        if ( !Entry.bScheduled )
        {
            Entry.bScheduled = true;
            Entry.PendingValue = SourceValue;
            MaterialWorkers().start( [pOwner = weak_from_this(), strName, Settings = m_Gamma]
                                     {
                                         Prepare( pOwner, strName, Settings );
                                     } );
        }

        return {};
    }

    void CLightingMaterials::Prepare( std::weak_ptr<CLightingMaterials> pOwner, const QString &strName, LightGamma_t Settings )
    {
        for ( ;; )
        {
            QImage Image;
            std::stop_token Token;
            bool bKeyed{};
            {
                const auto pCache = pOwner.lock();

                if ( !pCache )
                    return;

                QMutexLocker Lock( &pCache->m_Mutex );
                auto &Entry = pCache->m_Entries.at( strName );
                Token = Entry.Stop.get_token();
                Image = std::move( Entry.PendingValue );
                bKeyed = Entry.bKeyed;
            }
            auto pLevels = MaterialPyramid( Image, bKeyed, Settings, [&]
                                            {
                                                return Token.stop_requested() || pOwner.expired();
                                            } );

            const auto pCache = pOwner.lock();

            if ( !pCache )
                return;

            std::map<QObject *, std::function<void()>> Listeners;
            {
                QMutexLocker Lock( &pCache->m_Mutex );

                if ( Token.stop_requested() )
                    continue;

                auto &Entry = pCache->m_Entries.at( strName );
                Entry.bScheduled = false;
                Entry.pLevels = std::move( pLevels );

                if ( Entry.pLevels )
                    Listeners.swap( Entry.Callbacks );
            }

            if ( auto *pApp = QCoreApplication::instance() )
                for ( auto &[pView, fnNotify] : Listeners )
                    QMetaObject::invokeMethod( pApp, std::move( fnNotify ), Qt::QueuedConnection );

            return;
        }
    }
}
