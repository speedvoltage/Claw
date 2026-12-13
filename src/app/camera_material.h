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

    inline ToolMaterial GetToolMaterial( QStringView strName )
    {
        const auto fnIs = [&]( const char *pszCandidate )
        {
            return strName.compare( QLatin1StringView( pszCandidate ), Qt::CaseInsensitive ) == 0;
        };

        if ( fnIs( "solidhint" ) )
            return ToolMaterial::SolidHint;

        if ( fnIs( "hint" ) || fnIs( "skip" ) || fnIs( "bevelhint" ) )
            return ToolMaterial::HintSkip;

        if ( fnIs( "aaatrigger" ) || fnIs( "aatrigger" ) || fnIs( "trigger" ) )
            return ToolMaterial::Trigger;

        if ( fnIs( "clip" ) || fnIs( "playerclip" ) || fnIs( "monsterclip" ) || fnIs( "clipbevel" ) || fnIs( "cliphull1" ) ||
             fnIs( "cliphull2" ) || fnIs( "cliphull3" ) || fnIs( "clipbevelbrush" ) )
            return ToolMaterial::Clip;

        if ( fnIs( "null" ) )
            return ToolMaterial::Null;

        if ( fnIs( "origin" ) || fnIs( "nodraw" ) || fnIs( "boundingbox" ) || fnIs( "bevel" ) || fnIs( "contentempty" ) || fnIs( "contentsolid" ) ||
             fnIs( "contentwater" ) || fnIs( "contentlava" ) || fnIs( "contentslime" ) || fnIs( "contenttranslucent" ) )
            return ToolMaterial::Other;

        return ToolMaterial::None;
    }

    inline bool TranslucentToolMaterial( ToolMaterial Material )
    {
        return Material != ToolMaterial::None && Material != ToolMaterial::Null;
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
