#include "sprite.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace pble
{
    namespace
    {
        constexpr std::size_t HEADER_BYTES = 40;
        constexpr std::size_t FRAME_HEADER_BYTES = 16;
        constexpr std::size_t COLOR_CHANNELS = 3;
        constexpr std::size_t PIXEL_CHANNELS = 4;
        constexpr std::size_t FULL_PALETTE_SIZE = 256;
        constexpr std::uint8_t LAST_PALETTE_INDEX = 255;

        std::uint8_t ByteAt( std::string_view strBytes, std::size_t iOffset )
        {
            return static_cast<std::uint8_t>( strBytes[iOffset] );
        }

        std::uint32_t Uint32At( std::string_view strBytes, std::size_t iOffset )
        {
            return std::uint32_t{ ByteAt( strBytes, iOffset ) } | ( std::uint32_t{ ByteAt( strBytes, iOffset + 1 ) } << 8 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 2 ) } << 16 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 3 ) } << 24 );
        }

        class CSpriteReader
        {
        public:
            explicit CSpriteReader( std::string_view strBytes )
                : m_strBytes( strBytes )
            {
            }

            SpriteReadResult Read()
            {
                if ( m_strBytes.size() > MAX_SPRITE_BYTES )
                    return SpriteError_t{ "GoldSrc sprite exceeds the file size limit." };

                if ( !ReadHeader() || !ReadPalette() || !ReadEntries() )
                    return std::move( m_Error );

                if ( Remaining() != 0 )
                {
                    Fail( "has trailing data after the last frame", m_iPosition );

                    return std::move( m_Error );
                }

                auto IndicesValue = m_FramePixels.begin();

                for ( auto &Entry : m_Sprite.FramesValue )
                {
                    if ( auto *pSingle = std::get_if<SpriteFrame_t>( &Entry ) )
                    {
                        Expand( *pSingle, *IndicesValue++ );
                    }
                    else
                    {
                        for ( auto &Frame : std::get<SpriteGroup_t>( Entry ).FramesValue )
                            Expand( Frame, *IndicesValue++ );
                    }
                }

                return std::move( m_Sprite );
            }

        private:
            bool Fail( std::string_view strMessage, std::size_t iOffset )
            {
                m_Error.strMessage = "GoldSrc sprite " + std::string( strMessage ) + " at byte " + std::to_string( iOffset ) + ".";

                return false;
            }

            std::size_t Remaining() const
            {
                return m_strBytes.size() - m_iPosition;
            }

            std::uint32_t TakeUint32()
            {
                const auto iValue = Uint32At( m_strBytes, m_iPosition );
                m_iPosition += 4;

                return iValue;
            }

            static float AsFloat( std::uint32_t iValue )
            {
                static_assert( std::numeric_limits<float>::is_iec559 && sizeof( float ) == sizeof( iValue ) );

                return std::bit_cast<float>( iValue );
            }

            bool ReadHeader()
            {
                if ( Remaining() < HEADER_BYTES )
                    return Fail( "has a truncated header", m_iPosition );

                if ( !m_strBytes.starts_with( "IDSP" ) )
                    return Fail( "has an invalid IDSP signature", 0 );

                if ( Uint32At( m_strBytes, 4 ) != 2 )
                    return Fail( "uses an unsupported IDSP version", 4 );

                const auto iOrientation = Uint32At( m_strBytes, 8 );

                if ( iOrientation > static_cast<unsigned>( SpriteOrientation::ViewParallelOriented ) )
                    return Fail( "uses an unsupported orientation", 8 );

                m_Sprite.Orientation = static_cast<SpriteOrientation>( iOrientation );
                const auto iFormat = Uint32At( m_strBytes, 12 );

                if ( iFormat > static_cast<unsigned>( SpriteTextureFormat::AlphaTest ) )
                    return Fail( "uses an unsupported texture format", 12 );

                m_Sprite.Format = static_cast<SpriteTextureFormat>( iFormat );

                m_Sprite.flRadius = AsFloat( Uint32At( m_strBytes, 16 ) );

                if ( !std::isfinite( m_Sprite.flRadius ) || m_Sprite.flRadius < 0 )
                    return Fail( "has an invalid bounding radius", 16 );

                m_Sprite.nMaxWidth = Uint32At( m_strBytes, 20 );
                m_Sprite.nMaxHeight = Uint32At( m_strBytes, 24 );

                if ( m_Sprite.nMaxWidth == 0 || m_Sprite.nMaxWidth > MAX_SPRITE_DIMENSION ||
                     m_Sprite.nMaxHeight == 0 || m_Sprite.nMaxHeight > MAX_SPRITE_DIMENSION )
                    return Fail( "has maximum dimensions outside the supported range", 20 );

                m_nEntryCount = Uint32At( m_strBytes, 28 );

                if ( m_nEntryCount == 0 || m_nEntryCount > MAX_SPRITE_FRAMES )
                    return Fail( "has a frame entry count outside the supported range", 28 );

                m_Sprite.flBeamLength = AsFloat( Uint32At( m_strBytes, 32 ) );

                if ( !std::isfinite( m_Sprite.flBeamLength ) )
                    return Fail( "has an invalid beam length", 32 );

                const auto iSync = Uint32At( m_strBytes, 36 );

                if ( iSync > 1 )
                    return Fail( "uses an unsupported synchronization type", 36 );

                m_Sprite.bRandomSync = iSync == 1;

                m_iPosition = HEADER_BYTES;

                return true;
            }

            bool ReadPalette()
            {
                if ( Remaining() < 2 )
                    return Fail( "has a truncated palette count", m_iPosition );

                const auto iColors = std::size_t{ ByteAt( m_strBytes, m_iPosition ) } | ( std::size_t{ ByteAt( m_strBytes, m_iPosition + 1 ) } << 8 );

                if ( iColors == 0 || iColors > FULL_PALETTE_SIZE )
                    return Fail( "has a palette count outside the supported range", m_iPosition );

                if ( ( m_Sprite.Format == SpriteTextureFormat::IndexAlpha || m_Sprite.Format == SpriteTextureFormat::AlphaTest ) &&
                     iColors != FULL_PALETTE_SIZE )
                    return Fail( "requires a 256-entry palette for its texture format", m_iPosition );

                m_iPosition += 2;

                const auto nSize = iColors * COLOR_CHANNELS;

                if ( Remaining() < nSize )
                    return Fail( "has a truncated palette", m_iPosition );

                m_strPalette = m_strBytes.substr( m_iPosition, nSize );
                m_iPosition += nSize;

                return true;
            }

            bool ReadEntries()
            {
                if ( m_nEntryCount > Remaining() / ( 4 + FRAME_HEADER_BYTES + 1 ) )
                    return Fail( "has a truncated frame list", m_iPosition );

                m_Sprite.FramesValue.reserve( m_nEntryCount );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < m_nEntryCount; ++iLoopIndex )
                {
                    if ( Remaining() < 4 )
                        return Fail( "has a truncated frame type", m_iPosition );

                    const auto iType = TakeUint32();

                    if ( iType == 0 )
                    {
                        auto &Entry = m_Sprite.FramesValue.emplace_back( std::in_place_type<SpriteFrame_t> );

                        if ( !ReadFrame( std::get<SpriteFrame_t>( Entry ) ) )
                            return false;
                    }
                    else if ( iType == 1 )
                    {
                        auto &Entry = m_Sprite.FramesValue.emplace_back( std::in_place_type<SpriteGroup_t> );

                        if ( !ReadGroup( std::get<SpriteGroup_t>( Entry ) ) )
                            return false;
                    }
                    else
                    {
                        return Fail( "uses an unsupported frame type", m_iPosition - 4 );
                    }
                }

                return true;
            }

            bool ReadGroup( SpriteGroup_t &Group )
            {
                if ( Remaining() < 4 )
                    return Fail( "has a truncated frame group count", m_iPosition );

                const auto nCount = TakeUint32();

                if ( nCount == 0 || nCount > MAX_SPRITE_FRAMES - m_FramePixels.size() )
                    return Fail( "has a frame group count outside the supported range", m_iPosition - 4 );

                if ( nCount > Remaining() / ( 4 + FRAME_HEADER_BYTES + 1 ) )
                    return Fail( "has a truncated frame group", m_iPosition );

                Group.CumulativeEndSeconds.reserve( nCount );
                float flPrevious{};

                for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                {
                    const auto flTime = AsFloat( TakeUint32() );

                    if ( !std::isfinite( flTime ) || flTime <= flPrevious )
                        return Fail( "requires finite, strictly increasing positive group end times", m_iPosition - 4 );

                    Group.CumulativeEndSeconds.push_back( flTime );
                    flPrevious = flTime;
                }

                Group.FramesValue.reserve( nCount );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                {
                    if ( !ReadFrame( Group.FramesValue.emplace_back() ) )
                        return false;
                }

                return true;
            }

            bool ReadFrame( SpriteFrame_t &Frame )
            {
                if ( m_FramePixels.size() == MAX_SPRITE_FRAMES )
                    return Fail( "exceeds the total frame limit", m_iPosition );

                if ( Remaining() < FRAME_HEADER_BYTES )
                    return Fail( "has a truncated frame header", m_iPosition );

                Frame.iOriginX = std::bit_cast<std::int32_t>( TakeUint32() );
                Frame.iOriginY = std::bit_cast<std::int32_t>( TakeUint32() );
                Frame.nWidth = TakeUint32();
                Frame.nHeight = TakeUint32();

                if ( Frame.nWidth == 0 || Frame.nWidth > m_Sprite.nMaxWidth ||
                     Frame.nHeight == 0 || Frame.nHeight > m_Sprite.nMaxHeight )
                    return Fail( "has frame dimensions outside its declared maximum bounds", m_iPosition - 8 );

                const auto nCount = std::size_t{ Frame.nWidth } * Frame.nHeight;

                if ( nCount > Remaining() )
                    return Fail( "has truncated frame pixels", m_iPosition );

                if ( nCount > ( MAX_SPRITE_DECODED_BYTES - m_nDecodedBytes ) / PIXEL_CHANNELS )
                    return Fail( "exceeds the decoded image size limit", m_iPosition );

                const auto strIndices = m_strBytes.substr( m_iPosition, nCount );
                const auto iColors = m_strPalette.size() / COLOR_CHANNELS;

                if ( iColors < FULL_PALETTE_SIZE )
                {
                    const auto Invalid = std::ranges::find_if( strIndices, [&]( char iIndex )
                                                               {
                                                                   return static_cast<std::uint8_t>( iIndex ) >= iColors;
                                                               } );

                    if ( Invalid != strIndices.end() )
                        return Fail( "references an index outside its palette", m_iPosition + static_cast<std::size_t>( Invalid - strIndices.begin() ) );
                }

                m_FramePixels.push_back( strIndices );
                m_iPosition += nCount;
                m_nDecodedBytes += nCount * PIXEL_CHANNELS;

                return true;
            }

            void Expand( SpriteFrame_t &Frame, std::string_view strIndices ) const
            {
                Frame.RGBAValue.resize( strIndices.size() * PIXEL_CHANNELS );
                const bool bIndexAlpha = m_Sprite.Format == SpriteTextureFormat::IndexAlpha;
                const bool bAlphaTest = m_Sprite.Format == SpriteTextureFormat::AlphaTest;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < strIndices.size(); ++iLoopIndex )
                {
                    const auto iIndex = ByteAt( strIndices, iLoopIndex );
                    const auto iColor = std::size_t{ bIndexAlpha ? LAST_PALETTE_INDEX : iIndex } * COLOR_CHANNELS;
                    const auto iPixel = iLoopIndex * PIXEL_CHANNELS;
                    Frame.RGBAValue[iPixel] = ByteAt( m_strPalette, iColor );
                    Frame.RGBAValue[iPixel + 1] = ByteAt( m_strPalette, iColor + 1 );
                    Frame.RGBAValue[iPixel + 2] = ByteAt( m_strPalette, iColor + 2 );
                    Frame.RGBAValue[iPixel + 3] = bIndexAlpha ? iIndex : ( bAlphaTest && iIndex == LAST_PALETTE_INDEX ? 0 : 255 );
                }
            }

            std::string_view m_strBytes;
            std::size_t m_iPosition{};
            std::size_t m_nEntryCount{};
            std::size_t m_nDecodedBytes{};
            std::string_view m_strPalette;
            std::vector<std::string_view> m_FramePixels;
            GoldSrcSprite_t m_Sprite;
            SpriteError_t m_Error;
        };
    }

    SpriteReadResult ReadGoldSrcSprite( std::string_view strBytes )
    {
        return CSpriteReader( strBytes ).Read();
    }
}
