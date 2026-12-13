#pragma once

#include <QPalette>

namespace pble
{
    inline QPalette SteamOlivePalette()
    {
        const QColor Panel( "#4c5844" );
        const QColor Text( "#eef0e5" );
        const QColor Inset( "#3e4637" );
        const QColor Brass( "#c4b550" );
        const QColor Ink( "#252b20" );
        const QColor Muted( "#adb4a2" );
        QPalette PaletteValue( Panel );
        PaletteValue.setColor( QPalette::Window, Panel );
        PaletteValue.setColor( QPalette::WindowText, Text );
        PaletteValue.setColor( QPalette::Button, Panel );
        PaletteValue.setColor( QPalette::ButtonText, Text );
        PaletteValue.setColor( QPalette::Base, Inset );
        PaletteValue.setColor( QPalette::AlternateBase, QColor( "#46503e" ) );
        PaletteValue.setColor( QPalette::Text, Text );
        PaletteValue.setColor( QPalette::PlaceholderText, QColor( "#c1c6b5" ) );
        PaletteValue.setColor( QPalette::Light, QColor( "#89957e" ) );
        PaletteValue.setColor( QPalette::Midlight, QColor( "#68755e" ) );
        PaletteValue.setColor( QPalette::Mid, QColor( "#414a39" ) );
        PaletteValue.setColor( QPalette::Dark, QColor( "#30382a" ) );
        PaletteValue.setColor( QPalette::Shadow, Ink );
        PaletteValue.setColor( QPalette::BrightText, Qt::white );
        PaletteValue.setColor( QPalette::Highlight, Brass );
        PaletteValue.setColor( QPalette::Accent, Brass );
        PaletteValue.setColor( QPalette::HighlightedText, Ink );
        PaletteValue.setColor( QPalette::ToolTipBase, QColor( "#e6e5cb" ) );
        PaletteValue.setColor( QPalette::ToolTipText, Ink );
        PaletteValue.setColor( QPalette::Link, QColor( "#efdc80" ) );
        PaletteValue.setColor( QPalette::LinkVisited, QColor( "#dfc5a5" ) );

        for ( auto Role : { QPalette::WindowText, QPalette::Text, QPalette::ButtonText } )
            PaletteValue.setColor( QPalette::Disabled, Role, Muted );

        return PaletteValue;
    }
}
