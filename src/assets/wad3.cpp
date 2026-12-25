#include "wad3.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <utility>

namespace claw
{

using std::string_view;

namespace
{

constexpr std::size_t WAD_HEADER_BYTES = 12;
constexpr std::size_t DIRECTORY_ENTRY_BYTES = 32;
constexpr std::size_t MIP_HEADER_BYTES = 40;
constexpr std::size_t PALETTE_COLORS = 256;
constexpr std::size_t PALETTE_BYTES = PALETTE_COLORS * 3;
constexpr std::size_t RGBA_BYTES_PER_PIXEL = 4;
constexpr std::uint8_t MIP_TEXTURE_TYPE = 0x43;

bool Contains( string_view strBytes, std::size_t iOffset, std::size_t nLength )
{
    return iOffset <= strBytes.size() && nLength <= strBytes.size() - iOffset;
}

std::uint8_t ByteAt( string_view strBytes, std::size_t iOffset )
{
    return static_cast<std::uint8_t>( strBytes[iOffset] );
}

std::uint32_t Uint32At( string_view strBytes, std::size_t iOffset )
{
    return std::uint32_t{ ByteAt( strBytes, iOffset ) } | ( std::uint32_t{ ByteAt( strBytes, iOffset + 1 ) } << 8 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 2 ) } << 16 ) | ( std::uint32_t{ ByteAt( strBytes, iOffset + 3 ) } << 24 );
}

string_view TextureName( string_view strField )
{
    const auto iEnd = strField.find( '\0' );

    if ( iEnd == 0 || iEnd == string_view::npos )
        return {};

    const auto strName = strField.substr( 0, iEnd );

    if ( !std::ranges::all_of( strName, []( unsigned char iCh )
                               {
                                   return iCh >= 0x21 && iCh <= 0x7e;
                               } ) )
        return {};

    return strName;
}

WADError_t EntryError( std::size_t iIndex, string_view strMessage )
{
    return { "WAD3 entry " + std::to_string( iIndex + 1 ) + " " + std::string( strMessage ) + "." };
}

std::variant<MipTexture_t, string_view> ReadMipTexture( string_view strLump, string_view strName )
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

    return MipTexture_t{ strName, nWidth, nHeight, strLump.substr( 0, iPaletteOffset + PALETTE_BYTES ),
                         strLump.substr( Uint32At( strLump, 24 ), std::size_t{ nWidth } * nHeight ),
                         strLump.substr( iPaletteOffset, PALETTE_BYTES ) };
}

bool UsesDecalInk( const MipTexture_t &Texture )
{
    const auto strInk = Texture.strPalette.substr( 255 * 3 );

    return Texture.strName.front() == '{' && ( ByteAt( strInk, 0 ) != 0 || ByteAt( strInk, 1 ) != 0 || ByteAt( strInk, 2 ) != 255 );
}

WADTexture_t Expand( const MipTexture_t &Indexed )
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

TextureIndexResult ReadWADIndex( string_view strBytes )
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

    std::vector<MipTexture_t> Indexed;
    Indexed.reserve( nCount );
    std::size_t iSkipped{};
    std::size_t nDecodedBytes{};

    for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
    {
        const auto strEntry = strBytes.substr( iDirectory + iLoopIndex * DIRECTORY_ENTRY_BYTES, DIRECTORY_ENTRY_BYTES );
        const auto iOffset = Uint32At( strEntry, 0 );
        const auto nDiskSize = Uint32At( strEntry, 4 );
        const auto nLogicalSize = Uint32At( strEntry, 8 );

        if ( nLogicalSize > std::uint32_t{ std::numeric_limits<std::int32_t>::max() } || !Contains( strBytes, iOffset, nDiskSize ) )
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

        if ( const auto *pError = std::get_if<string_view>( &Mip ) )
            return EntryError( iLoopIndex, *pError );

        const auto &Texture = std::get<MipTexture_t>( Mip );
        const auto nRGBABytes = Texture.strPixels.size() * RGBA_BYTES_PER_PIXEL * ( UsesDecalInk( Texture ) ? 2 : 1 );

        if ( nRGBABytes > MAX_WAD_DECODED_BYTES - nDecodedBytes )
            return EntryError( iLoopIndex, "exceeds the decoded texture byte limit" );

        nDecodedBytes += nRGBABytes;
        Indexed.push_back( Texture );
    }

    return TextureIndex_t{ std::move( Indexed ), iSkipped };
}

TextureIndexResult ReadBSPTextures( string_view strBytes )
{
    // Peter: BSP30 lump 2 contains offsets relative to the texture directory.
    // https://github.com/ValveSoftware/halflife/blob/master/utils/common/bspfile.h
    constexpr std::size_t HEADER_SIZE = 4 + 15 * 8;

    if ( strBytes.size() < HEADER_SIZE || Uint32At( strBytes, 0 ) != 30 )
        return WADError_t{ "Expected a GoldSrc version 30 BSP." };

    const auto iStart = Uint32At( strBytes, 20 );
    const auto nSize = Uint32At( strBytes, 24 );

    if ( iStart < HEADER_SIZE || nSize < 4 || nSize > MAX_WAD_BYTES || !Contains( strBytes, iStart, nSize ) )
        return WADError_t{ "Invalid BSP texture lump." };

    const auto strTextures = strBytes.substr( iStart, nSize );
    const auto nCount = Uint32At( strTextures, 0 );

    if ( nCount > MAX_WAD_TEXTURES || !Contains( strTextures, 4, nCount * 4 ) )
        return WADError_t{ "Invalid BSP texture count." };

    TextureIndex_t Result;
    std::vector<std::uint32_t> Offsets;

    for ( std::size_t i = 0; i < nCount; ++i )
    {
        const auto iOffset = Uint32At( strTextures, 4 + i * 4 );

        if ( iOffset == 0xffffffff )
        {
            ++Result.nSkipped;
            continue;
        }

        if ( iOffset < 4 + nCount * 4 || !Contains( strTextures, iOffset, MIP_HEADER_BYTES ) )
            return WADError_t{ "Invalid BSP mip texture offset." };

        Offsets.push_back( iOffset );
    }

    std::ranges::sort( Offsets );
    Offsets.push_back( nSize );

    for ( std::size_t i = 1; i < Offsets.size(); ++i )
    {
        const auto strMip = strTextures.substr( Offsets[i - 1], Offsets[i] - Offsets[i - 1] );

        if ( strMip.size() < MIP_HEADER_BYTES )
            return WADError_t{ "Overlapping BSP mip texture headers." };

        const auto strName = TextureName( strMip.substr( 0, 16 ) );
        const auto nWidth = Uint32At( strMip, 16 );
        const auto nHeight = Uint32At( strMip, 20 );

        if ( strName.empty() || !nWidth || !nHeight || nWidth > MAX_WAD_TEXTURE_DIMENSION || nHeight > MAX_WAD_TEXTURE_DIMENSION || nWidth % 16 || nHeight % 16 )
            return WADError_t{ "Invalid BSP texture name or dimensions." };

        if ( strMip.substr( 24, 16 ).find_first_not_of( '\0' ) == string_view::npos )
        {
            Result.Textures.push_back( { strName, nWidth, nHeight, {}, {}, {} } );
            continue;
        }

        const auto Mip = ReadMipTexture( strMip, strName );

        if ( const auto pError = std::get_if<string_view>( &Mip ) )
            return WADError_t{ "BSP texture " + std::string( strName ) + " " + std::string( *pError ) + "." };

        Result.Textures.push_back( std::get<MipTexture_t>( Mip ) );
    }

    return Result;
}

std::variant<std::string, WADError_t> WriteWAD3( std::span<const string_view> Mips )
{
    if ( Mips.empty() || Mips.size() > MAX_WAD_TEXTURES )
        return WADError_t{ "Select between 1 and " + std::to_string( MAX_WAD_TEXTURES ) + " textures." };

    std::string strBytes( WAD_HEADER_BYTES, '\0' );
    std::string strTable( Mips.size() * DIRECTORY_ENTRY_BYTES, '\0' );
    strBytes.replace( 0, 4, "WAD3" );

    const auto fnStore = []( std::string &strData, std::size_t iOffset, std::size_t nValue )
    {
        for ( int i = 0; i < 4; ++i )
            strData[iOffset + i] = static_cast<char>( ( nValue >> ( 8 * i ) ) & 255 );
    };

    fnStore( strBytes, 4, Mips.size() );
    std::size_t nDecoded{};

    for ( std::size_t i = 0; i < Mips.size(); ++i )
    {
        const auto strName = TextureName( Mips[i].substr( 0, 16 ) );
        const auto Parsed = ReadMipTexture( Mips[i], strName );

        if ( const auto pError = std::get_if<string_view>( &Parsed ) )
            return EntryError( i, *pError );

        const auto &Texture = std::get<MipTexture_t>( Parsed );
        const auto nSize = ( Texture.strMip.size() + 3 ) & ~std::size_t{ 3 };
        nDecoded += Texture.strPixels.size() * RGBA_BYTES_PER_PIXEL * ( UsesDecalInk( Texture ) ? 2 : 1 );

        if ( nDecoded > MAX_WAD_DECODED_BYTES || nSize > MAX_WAD_BYTES - strTable.size() - strBytes.size() )
            return EntryError( i, "exceeds the archive size budget" );

        const auto iEntry = i * DIRECTORY_ENTRY_BYTES;
        fnStore( strTable, iEntry, strBytes.size() );
        fnStore( strTable, iEntry + 4, nSize );
        fnStore( strTable, iEntry + 8, nSize );
        strTable[iEntry + 12] = MIP_TEXTURE_TYPE;
        strTable.replace( iEntry + 16, strName.size(), strName );
        strBytes.append( Texture.strMip );
        strBytes.append( nSize - Texture.strMip.size(), '\0' );
    }

    fnStore( strBytes, 8, strBytes.size() );
    strBytes += strTable;

    return strBytes;
}

WADReadResult ReadWAD3( string_view strBytes )
{
    const auto Index = ReadWADIndex( strBytes );

    if ( const auto pError = std::get_if<WADError_t>( &Index ) )
        return *pError;

    const auto &Data = std::get<TextureIndex_t>( Index );
    const auto &Indexed = Data.Textures;
    WADArchive_t Archive{ {}, Data.nSkipped };
    Archive.Textures.reserve( Indexed.size() );

    for ( const auto &Texture : Indexed )
        Archive.Textures.push_back( Expand( Texture ) );

    return Archive;
}

}
