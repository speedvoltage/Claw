#include "wad3.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace claw
{
    namespace
    {
        constexpr std::size_t WAD_HEADER_BYTES = 12;
        constexpr std::size_t DIRECTORY_ENTRY_BYTES = 32;
        constexpr std::size_t MIP_HEADER_BYTES = 40;
        constexpr std::size_t PALETTE_COLORS = 256;
        constexpr std::size_t PALETTE_BYTES = PALETTE_COLORS * 3;
        constexpr std::size_t RGBA_BYTES_PER_PIXEL = 4;
        constexpr std::uint8_t MIP_TEXTURE_TYPE = 0x43;

        bool Contains( std::string_view strBytes, std::size_t iOffset, std::size_t nLength )
        {
            return iOffset <= strBytes.size() && nLength <= strBytes.size() - iOffset;
        }

        std::uint8_t ByteAt( std::string_view strBytes, std::size_t iOffset )
        {
            return static_cast<std::uint8_t>( strBytes[iOffset] );
        }

        std::uint32_t Uint32At( std::string_view strBytes, std::size_t iOffset )
        {
            return std::uint32_t{ ByteAt( strBytes, iOffset ) } | ( std::uint32_t{ ByteAt( strBytes, iOffset + 1 ) } << 8 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 2 ) } << 16 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 3 ) } << 24 );
        }

        std::string_view TextureName( std::string_view strField )
        {
            const auto iEnd = strField.find( '\0' );

            if ( iEnd == 0 || iEnd == std::string_view::npos )
                return {};

            const auto strName = strField.substr( 0, iEnd );

            if ( !std::ranges::all_of( strName, []( unsigned char iCh )
                                       {
                                           return iCh >= 0x21 && iCh <= 0x7e;
                                       } ) )
                return {};

            return strName;
        }

        WADError_t EntryError( std::size_t iIndex, std::string_view strMessage )
        {
            return { "WAD3 entry " + std::to_string( iIndex + 1 ) + " " + std::string( strMessage ) + "." };
        }

        struct IndexedTexture_t
        {
            std::string_view strName;
            std::uint32_t nWidth;
            std::uint32_t nHeight;
            std::string_view strPixels;
            std::string_view strPalette;
        };

        std::variant<IndexedTexture_t, std::string_view> ReadMipTexture( std::string_view strLump, std::string_view strName )
        {
            if ( strLump.size() < MIP_HEADER_BYTES )
                return "has a truncated mip texture header";

            if ( TextureName( strLump.substr( 0, 16 ) ).empty() )
                return "has an invalid name in its mip texture header";

            const auto nWidth = Uint32At( strLump, 16 );
            const auto nHeight = Uint32At( strLump, 20 );

            if ( nWidth == 0 || nHeight == 0 || nWidth % 16 != 0 || nHeight % 16 != 0 )
                return "requires width and height in positive multiples of 16";

            if ( nWidth > MAX_WAD_TEXTURE_DIMENSION || nHeight > MAX_WAD_TEXTURE_DIMENSION )
                return "exceeds the texture dimension limit";

            std::size_t iEnd = MIP_HEADER_BYTES;

            for ( unsigned iLevel = 0; iLevel < 4; ++iLevel )
            {
                const auto iOffset = Uint32At( strLump, 24 + 4 * iLevel );
                const auto nCount = std::size_t{ nWidth >> iLevel } * ( nHeight >> iLevel );

                if ( iOffset < iEnd || !Contains( strLump, iOffset, nCount ) )
                    return "has an invalid mip interval";

                iEnd = iOffset + nCount;
            }

            if ( !Contains( strLump, iEnd, 2 ) )
                return "is missing its palette count";

            const auto iColors = std::uint16_t( ByteAt( strLump, iEnd ) | ( std::uint16_t{ ByteAt( strLump, iEnd + 1 ) } << 8 ) );

            if ( iColors != PALETTE_COLORS )
                return "requires a 256-entry RGB palette";

            const auto iPaletteOffset = iEnd + 2;

            if ( !Contains( strLump, iPaletteOffset, PALETTE_BYTES ) )
                return "has a truncated RGB palette";

            return IndexedTexture_t{ strName, nWidth, nHeight,
                                     strLump.substr( Uint32At( strLump, 24 ), std::size_t{ nWidth } * nHeight ),
                                     strLump.substr( iPaletteOffset, PALETTE_BYTES ) };
        }

        bool UsesDecalInk( const IndexedTexture_t &Texture )
        {
            const auto strInk = Texture.strPalette.substr( 255 * 3 );

            return Texture.strName.front() == '{' && ( ByteAt( strInk, 0 ) != 0 || ByteAt( strInk, 1 ) != 0 || ByteAt( strInk, 2 ) != 255 );
        }

        WADTexture_t Expand( const IndexedTexture_t &Indexed )
        {
            WADTexture_t Texture{ std::string( Indexed.strName ), Indexed.nWidth, Indexed.nHeight,
                                  std::vector<std::uint8_t>( Indexed.strPixels.size() * RGBA_BYTES_PER_PIXEL ) };
            const bool bMasked = Indexed.strName.front() == '{';

            if ( UsesDecalInk( Indexed ) )
                Texture.DecalRGBA.resize( Texture.RGBAValue.size() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Indexed.strPixels.size(); ++iLoopIndex )
            {
                const auto iIndex = ByteAt( Indexed.strPixels, iLoopIndex );
                const auto iColor = std::size_t{ iIndex } * 3;
                const auto iPixel = iLoopIndex * RGBA_BYTES_PER_PIXEL;
                Texture.RGBAValue[iPixel] = ByteAt( Indexed.strPalette, iColor );
                Texture.RGBAValue[iPixel + 1] = ByteAt( Indexed.strPalette, iColor + 1 );
                Texture.RGBAValue[iPixel + 2] = ByteAt( Indexed.strPalette, iColor + 2 );
                Texture.RGBAValue[iPixel + 3] = bMasked && iIndex == 255 ? 0 : 255;

                if ( !Texture.DecalRGBA.empty() )
                {
                    for ( std::size_t iChannel = 0; iChannel < 3; ++iChannel )
                        Texture.DecalRGBA[iPixel + iChannel] = ByteAt( Indexed.strPalette, 255 * 3 + iChannel );

                    Texture.DecalRGBA[iPixel + 3] = iIndex;
                }
            }

            return Texture;
        }
    }

    WADReadResult ReadWAD3( std::string_view strBytes )
    {
        if ( strBytes.size() > MAX_WAD_BYTES )
            return WADError_t{ "WAD3 archive exceeds the file size limit." };

        if ( strBytes.size() < WAD_HEADER_BYTES || !strBytes.starts_with( "WAD3" ) )
            return WADError_t{ "Invalid or truncated WAD3 archive header." };

        const auto nCount = Uint32At( strBytes, 4 );

        if ( nCount > MAX_WAD_TEXTURES )
            return WADError_t{ "WAD3 directory count is out of range." };

        const auto iDirectory = Uint32At( strBytes, 8 );
        const auto nDirectorySize = nCount * DIRECTORY_ENTRY_BYTES;

        if ( ( nCount != 0 && iDirectory < WAD_HEADER_BYTES ) || !Contains( strBytes, iDirectory, nDirectorySize ) )
            return WADError_t{ "WAD3 directory is outside the archive." };

        const auto iDirectoryEnd = iDirectory + nDirectorySize;

        std::vector<IndexedTexture_t> Indexed;
        Indexed.reserve( nCount );
        std::size_t iSkipped{};
        std::size_t nDecodedBytes{};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
        {
            const auto strEntry = strBytes.substr( iDirectory + iLoopIndex * DIRECTORY_ENTRY_BYTES, DIRECTORY_ENTRY_BYTES );
            const auto iOffset = Uint32At( strEntry, 0 );
            const auto nDiskSize = Uint32At( strEntry, 4 );
            const auto nLogicalSize = Uint32At( strEntry, 8 );

            if ( nLogicalSize > std::numeric_limits<std::int32_t>::max() || !Contains( strBytes, iOffset, nDiskSize ) )
                return EntryError( iLoopIndex, "has an invalid data offset or length" );

            if ( nDiskSize != 0 && ( iOffset < WAD_HEADER_BYTES || ( iOffset < iDirectoryEnd && iDirectory < iOffset + nDiskSize ) ) )
                return EntryError( iLoopIndex, "overlaps the archive header or directory" );

            if ( ByteAt( strEntry, 12 ) != MIP_TEXTURE_TYPE || ByteAt( strEntry, 13 ) != 0 )
            {
                ++iSkipped;

                continue;
            }

            if ( nDiskSize != nLogicalSize )
                return EntryError( iLoopIndex, "declares different lengths for uncompressed data" );

            const auto strName = TextureName( strEntry.substr( 16, 16 ) );

            if ( strName.empty() )
                return EntryError( iLoopIndex, "has an invalid directory name" );

            const auto Mip = ReadMipTexture( strBytes.substr( iOffset, nDiskSize ), strName );

            if ( const auto *pError = std::get_if<std::string_view>( &Mip ) )
                return EntryError( iLoopIndex, *pError );

            const auto &Texture = std::get<IndexedTexture_t>( Mip );
            const auto nRGBABytes = Texture.strPixels.size() * RGBA_BYTES_PER_PIXEL * ( UsesDecalInk( Texture ) ? 2 : 1 );

            if ( nRGBABytes > MAX_WAD_DECODED_BYTES - nDecodedBytes )
                return EntryError( iLoopIndex, "exceeds the decoded texture byte limit" );

            nDecodedBytes += nRGBABytes;
            Indexed.push_back( Texture );
        }

        WADArchive_t Archive{ {}, iSkipped };
        Archive.Textures.reserve( Indexed.size() );

        for ( const auto &Texture : Indexed )
            Archive.Textures.push_back( Expand( Texture ) );

        return Archive;
    }
}
