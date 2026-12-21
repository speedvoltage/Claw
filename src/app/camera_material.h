#pragma once

#include "view_state.h"

#include <algorithm>

namespace pble
{
    enum class ToolMaterial
    {
        None,
        HintSkip,
        SolidHint,
        Trigger,
        Clip,
        Null,
        Other
    };

    struct ToolTexture_t
    {
        const char *pszName;
        ToolMaterial Material;
    };

    inline constexpr ToolTexture_t TOOL_TEXTURES[] = {
        { "solidhint", ToolMaterial::SolidHint },
        { "hint", ToolMaterial::HintSkip },
        { "skip", ToolMaterial::HintSkip },
        { "bevelhint", ToolMaterial::HintSkip },
        { "aaatrigger", ToolMaterial::Trigger },
        { "aatrigger", ToolMaterial::Trigger },
        { "trigger", ToolMaterial::Trigger },
        { "clip", ToolMaterial::Clip },
        { "playerclip", ToolMaterial::Clip },
        { "monsterclip", ToolMaterial::Clip },
        { "clipbevel", ToolMaterial::Clip },
        { "cliphull1", ToolMaterial::Clip },
        { "cliphull2", ToolMaterial::Clip },
        { "cliphull3", ToolMaterial::Clip },
        { "clipbevelbrush", ToolMaterial::Clip },
        { "null", ToolMaterial::Null },
        { "origin", ToolMaterial::Other },
        { "nodraw", ToolMaterial::Other },
        { "boundingbox", ToolMaterial::Other },
        { "bevel", ToolMaterial::Other },
        { "contentempty", ToolMaterial::Other },
        { "contentsolid", ToolMaterial::Other },
        { "contentwater", ToolMaterial::Other },
        { "contentlava", ToolMaterial::Other },
        { "contentslime", ToolMaterial::Other },
        { "contenttranslucent", ToolMaterial::Other }
    };

    inline ToolMaterial GetToolMaterial( QStringView strName )
    {
        for ( const auto &Tool : TOOL_TEXTURES )
            if ( strName.compare( QLatin1StringView( Tool.pszName ), Qt::CaseInsensitive ) == 0 )
                return Tool.Material;

        return ToolMaterial::None;
    }

    inline bool VisibleMaterialFace( ToolMaterial Material, const ViewPreferences_t &Settings )
    {
        return ( Settings.bShowNullFaces || Material != ToolMaterial::Null ) &&
               ( Settings.bShowHintSkip || Material != ToolMaterial::SolidHint );
    }

    inline bool VisibleMaterialFace( const BrushFace_t &Face, const ViewPreferences_t &Settings )
    {
        return ( Settings.bShowNullFaces && Settings.bShowHintSkip ) ||
               VisibleMaterialFace( GetToolMaterial( QString::fromStdString( Face.Texture.strName ) ), Settings );
    }

    inline bool VisibleMaterialBrush( const CBrush &Brush, const ViewPreferences_t &Settings )
    {
        if ( Settings.bShowHintSkip && Settings.bShowTriggers && Settings.bShowClip && Settings.bShowNullFaces )
            return true;

        bool bVisibleFace = false;

        for ( const auto &Face : Brush.Faces() )
        {
            const auto KindValue = GetToolMaterial( QString::fromStdString( Face.Texture.strName ) );

            if ( ( !Settings.bShowHintSkip && KindValue == ToolMaterial::HintSkip ) ||
                 ( !Settings.bShowTriggers && KindValue == ToolMaterial::Trigger ) ||
                 ( !Settings.bShowClip && KindValue == ToolMaterial::Clip ) )
                return false;

            bVisibleFace |= VisibleMaterialFace( KindValue, Settings );
        }

        return bVisibleFace;
    }

    inline bool VisibleViewportBrush( const ViewState_t &State, ObjectID_t ID, const CBrush &Brush )
    {
        return !State.HiddenBrushes.contains( ID ) && VisibleMaterialBrush( Brush, State.Preferences );
    }

    inline bool VisibleTerrainMembers( std::span<const ObjectID_t> Members, const ViewState_t &State, const CDocument &Document )
    {
        const auto &Prefs = State.Preferences;

        if ( Prefs.bShowHintSkip && Prefs.bShowTriggers && Prefs.bShowClip && Prefs.bShowNullFaces )
            return State.HiddenBrushes.empty() || std::ranges::none_of( Members, [&]( auto ID )
                                                                        {
                                                                            return State.HiddenBrushes.contains( ID );
                                                                        } );

        bool bAnyVisible = false;

        for ( const auto ID : Members )
        {
            const auto *pBrush = Document.FindBrush( ID );

            if ( !pBrush || State.HiddenBrushes.contains( ID ) )
                return false;

            if ( VisibleMaterialBrush( *pBrush, Prefs ) )
                bAnyVisible = true;
            else if ( Prefs.bShowHintSkip || !std::ranges::all_of( pBrush->Faces(), []( const BrushFace_t &Face )
                                                                   {
                                                                       return GetToolMaterial( QString::fromStdString( Face.Texture.strName ) ) == ToolMaterial::SolidHint;
                                                                   } ) )
                return false;
        }

        return bAnyVisible;
    }
}
