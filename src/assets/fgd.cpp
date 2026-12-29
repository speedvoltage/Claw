#include "fgd.h"
#include "core/number_token.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace claw
{

using std::optional;
using std::string;
using std::string_view;

namespace
{

constexpr std::size_t MAX_SOURCE_BYTES = 8 * 1024 * 1024;
constexpr std::size_t MAX_CATALOG_BYTES = 32 * 1024 * 1024;
constexpr std::size_t MAX_SOURCES = 256;
constexpr std::size_t MAX_INCLUDE_DEPTH = 24;
constexpr std::size_t MAX_INHERITANCE_DEPTH = 64;
constexpr std::size_t MAX_DECLARATIONS = 8192;
constexpr std::size_t MAX_PROPERTIES = 65536;
constexpr std::size_t MAX_OPTIONS = 131072;
constexpr std::size_t MAX_BASES = 64;
constexpr std::size_t MAX_TEXT_BYTES = 65536;
constexpr std::size_t MAX_RESOLVED_BYTES = 64 * 1024 * 1024;
constexpr std::size_t MAX_WARNINGS = 512;

char Lower( char iCh )
{
    return iCh >= 'A' && iCh <= 'Z' ? char( iCh + ( 'a' - 'A' ) ) : iCh;
}

string Folded( string_view strValue )
{
    string strResult( strValue );
    std::ranges::transform( strValue, strResult.begin(), Lower );

    return strResult;
}

bool Equivalent( string_view strLeft, string_view strRight )
{
    return std::ranges::equal( strLeft, strRight, {}, Lower, Lower );
}

struct FGDFailure_t
{
    FGDDiagnostic_t Diagnostic;
    bool bSyntax{};
};

[[noreturn]] void Fail( FGDLocation_t Location, string strMessage )
{
    throw FGDFailure_t{ { std::move( Location ), std::move( strMessage ) } };
}

enum class TokenKind
{
    End,
    Word,
    Quoted,
    Directive,
    Open,
    Close,
    List,
    EndList,
    Equal,
    Colon,
    Comma,
    Plus
};

struct Token_t
{
    TokenKind KindValue{};
    string strText;
    std::size_t iLine{};
    std::size_t iColumn{};
};

optional<TokenKind> Syntax( char iCh )
{
    switch ( iCh )
    {
    case '@':
        return TokenKind::Directive;
    case '(':
        return TokenKind::Open;
    case ')':
        return TokenKind::Close;
    case '[':
        return TokenKind::List;
    case ']':
        return TokenKind::EndList;
    case '=':
        return TokenKind::Equal;
    case ':':
        return TokenKind::Colon;
    case ',':
        return TokenKind::Comma;
    case '+':
        return TokenKind::Plus;
    default:
        return {};
    }
}

bool Whitespace( char iCh )
{
    return iCh == ' ' || iCh == '\t' || iCh == '\n' || iCh == '\r';
}

bool Control( unsigned char iCh )
{
    return ( iCh < 32 && !Whitespace( char( iCh ) ) ) || iCh == 127;
}

class CSource
{
public:
    CSource( const std::filesystem::path &File, string_view strText )
        : m_File( File ), m_strText( strText )
    {
        if ( m_strText.starts_with( "\xef\xbb\xbf" ) )
            m_strText.remove_prefix( 3 );

        Advance();
    }

    FGDLocation_t Location() const
    {
        return { m_File, m_Token.iLine, m_Token.iColumn };
    }

    bool At( TokenKind KindValue ) const
    {
        return m_Token.KindValue == KindValue;
    }

    bool PropertyKeyReady() const
    {
        return At( TokenKind::Word ) || At( TokenKind::Quoted );
    }

    bool ValueReady() const
    {
        return At( TokenKind::Word ) || At( TokenKind::Quoted ) || At( TokenKind::Plus );
    }

    bool Take( TokenKind KindValue )
    {
        if ( !At( KindValue ) )
            return false;

        Advance();

        return true;
    }

    void Expect( TokenKind KindValue, string strMessage )
    {
        if ( !Take( KindValue ) )
            Error( std::move( strMessage ) );
    }

    [[noreturn]] void Error( string strMessage ) const
    {
        throw FGDFailure_t{ { Location(), std::move( strMessage ) }, true };
    }

    bool NextDirective()
    {
        // Peter: Advance through complete tokens so an @ in a comment or a
        // quoted description cannot turn into a recovery boundary.
        while ( !At( TokenKind::Directive ) && !At( TokenKind::End ) )
            Advance();

        return At( TokenKind::Directive );
    }

    string Word( string strMessage )
    {
        if ( !At( TokenKind::Word ) )
            Error( std::move( strMessage ) );

        return Consume();
    }

    string Identifier( string strMessage )
    {
        if ( At( TokenKind::Quoted ) && !m_Token.strText.empty() &&
             m_Token.strText.find_first_of( " \t\r\n\"" ) == string::npos )
            return Consume();

        return Word( std::move( strMessage ) );
    }

    bool TakeReadOnlyHint()
    {
        if ( !At( TokenKind::Word ) || !Equivalent( m_Token.strText, "readonly" ) )
            return false;

        const auto iNext = m_strText.find_first_not_of( " \t" );

        if ( iNext == string_view::npos || m_strText[iNext] != ':' )
            return false;

        Advance();

        return true;
    }

    bool NumericComponent() const
    {
        if ( !At( TokenKind::Word ) || !ParseFiniteNumber<double>( m_Token.strText ) )
            return false;

        // Peter: Numeric keys are legal. Do not consume the next property as a vector component.
        const auto iNext = m_strText.find_first_not_of( " \t\r\n" );

        return iNext == string_view::npos || m_strText[iNext] != '(';
    }

    string PropertyKey()
    {
        if ( !PropertyKeyReady() )
            Error( "Expected an FGD property key or ']'." );

        // Peter: Legacy ammo keys such as "Hand Grenade" are single identifiers.
        // Keep their spelling and spaces without joining adjacent label fragments.
        if ( At( TokenKind::Quoted ) && ( m_Token.strText.find_first_not_of( ' ' ) == string::npos ||
                                          m_Token.strText.find_first_of( "\t\r\n\"" ) != string::npos ) )
            Error( "Invalid quoted FGD property key." );

        return Consume();
    }

    string Quoted( string strMessage )
    {
        if ( !At( TokenKind::Quoted ) )
            Error( std::move( strMessage ) );

        auto strValue = Consume();

        while ( Take( TokenKind::Plus ) )
        {
            if ( !At( TokenKind::Quoted ) )
                Error( "Expected a quoted string after '+'." );

            if ( m_Token.strText.size() > MAX_TEXT_BYTES - strValue.size() )
                Fail( Location(), "The joined FGD text exceeds the size limit." );

            strValue += Consume();
        }

        return strValue;
    }

    string ReadValue()
    {
        if ( At( TokenKind::Quoted ) )
            return Quoted( "Expected an FGD text value." );

        if ( Take( TokenKind::Plus ) )
            return '+' + Word( "Expected a number after '+'." );

        return Word( "Expected an FGD value." );
    }

    template <class Value>
    Value Numeric( string strMessage )
    {
        const auto Start = Location();
        const auto Parsed = ParseFiniteNumber<Value>( ReadValue() );

        if ( !Parsed )
            Fail( Start, std::move( strMessage ) );

        return *Parsed;
    }

    void SkipHelper( FGDLocation_t Start )
    {
        std::size_t iDepth = 1;

        while ( iDepth )
        {
            if ( At( TokenKind::End ) || At( TokenKind::Directive ) )
                throw FGDFailure_t{ { Start, "Unterminated FGD helper arguments." }, true };

            if ( At( TokenKind::Open ) && ++iDepth > MAX_INCLUDE_DEPTH )
                Fail( Location(), "FGD helper nesting exceeds the limit." );

            if ( At( TokenKind::Close ) )
                --iDepth;

            Advance();
        }
    }

private:
    char Pop()
    {
        const char iCh = m_strText.front();
        m_strText.remove_prefix( 1 );

        if ( iCh == '\n' || iCh == '\r' )
        {
            if ( iCh == '\r' && m_strText.starts_with( '\n' ) )
                m_strText.remove_prefix( 1 );

            ++m_iLine;
            m_iColumn = 1;

            return '\n';
        }

        ++m_iColumn;

        return iCh;
    }

    void SkipTrivia()
    {
        while ( !m_strText.empty() )
        {
            if ( Whitespace( m_strText.front() ) )
            {
                Pop();
            }
            else if ( m_strText.starts_with( "//" ) )
            {
                while ( !m_strText.empty() && m_strText.front() != '\r' && m_strText.front() != '\n' )
                {
                    if ( Control( static_cast<unsigned char>( m_strText.front() ) ) )
                        Fail( { m_File, m_iLine, m_iColumn }, "Invalid control character in an FGD comment." );

                    Pop();
                }
            }
            else if ( m_strText.starts_with( "/*" ) )
            {
                const FGDLocation_t Start{ m_File, m_iLine, m_iColumn };
                Pop();
                Pop();

                while ( !m_strText.empty() && !m_strText.starts_with( "*/" ) )
                {
                    if ( Control( static_cast<unsigned char>( m_strText.front() ) ) )
                        Fail( { m_File, m_iLine, m_iColumn }, "Invalid control character in an FGD comment." );

                    Pop();
                }

                if ( m_strText.empty() )
                    Fail( Start, "Unterminated FGD block comment." );

                Pop();
                Pop();
            }
            else
            {
                break;
            }
        }
    }

    void Append( char iCh )
    {
        if ( Control( static_cast<unsigned char>( iCh ) ) )
            Fail( Location(), "Invalid control character in FGD text." );

        if ( m_Token.strText.size() >= MAX_TEXT_BYTES )
            Fail( Location(), "The FGD token exceeds the size limit." );

        m_Token.strText.push_back( iCh );
    }

    void Advance()
    {
        SkipTrivia();
        m_Token = { TokenKind::End, {}, m_iLine, m_iColumn };

        if ( m_strText.empty() )
            return;

        const auto iFirst = Pop();

        if ( const auto KindValue = Syntax( iFirst ) )
        {
            m_Token.KindValue = *KindValue;
        }
        else if ( iFirst == '"' )
        {
            m_Token.KindValue = TokenKind::Quoted;

            while ( !m_strText.empty() && m_strText.front() != '"' )
            {
                const char iCh = Pop();
                Append( iCh == '\\' && m_strText.starts_with( '"' ) ? Pop() : iCh );
            }

            if ( m_strText.empty() )
                Fail( Location(), "Unterminated FGD quoted string." );

            Pop();
        }
        else
        {
            m_Token.KindValue = TokenKind::Word;
            Append( iFirst );

            while ( !m_strText.empty() && !Whitespace( m_strText.front() ) && m_strText.front() != '"' &&
                    ( m_strText.front() == '+' || !Syntax( m_strText.front() ) ) &&
                    !m_strText.starts_with( "//" ) && !m_strText.starts_with( "/*" ) )
            {
                Append( Pop() );
            }
        }
    }

    string Consume()
    {
        auto strValue = std::move( m_Token.strText );
        Advance();

        return strValue;
    }

    const std::filesystem::path &m_File;
    string_view m_strText;
    Token_t m_Token;
    std::size_t m_iLine = 1;
    std::size_t m_iColumn = 1;
};

template <class T>
void overlayHint( optional<T> &Target, const optional<T> &Incoming )
{
    if ( Incoming )
        Target = Incoming;
}

void OverlayHints( FGDClass_t &Target, const FGDClass_t &Incoming, bool bJack )
{
    Target.EditorFlags |= Incoming.EditorFlags;
    overlayHint( Target.Offset, Incoming.Offset );
    overlayHint( Target.Group, Incoming.Group );
    overlayHint( Target.Shape, Incoming.Shape );
    overlayHint( Target.Particle, Incoming.Particle );
    overlayHint( Target.Instance, Incoming.Instance );
    Target.bNode |= Incoming.bNode;

    if ( Incoming.BobParameters )
    {
        Target.BobParameters = Incoming.BobParameters;
        Target.AlternateBobParameters = Incoming.AlternateBobParameters;
    }

    overlayHint( Target.Bounds, Incoming.Bounds );
    overlayHint( Target.Color, Incoming.Color );
    overlayHint( Target.VisualHelper, Incoming.VisualHelper );

    if ( Incoming.Sequence || Incoming.SequenceName )
    {
        Target.Sequence = Incoming.Sequence;
        Target.SequenceName = Incoming.SequenceName;
    }

    overlayHint( Target.Body, Incoming.Body );
    overlayHint( Target.Skin, Incoming.Skin );

    // Peter: An empty studio() or sprite() enables the helper without
    // clearing a path inherited from a base. Keep the declaring file with it.
    const auto fnAsset = [&]( auto &Path, auto &Source, const auto &NewPath, const auto &NewSource )
    {
        if ( NewPath && ( !bJack || !Path || !NewPath->empty() ) )
        {
            Path = NewPath;
            Source = NewSource;
        }
    };

    fnAsset( Target.Studio, Target.StudioSource, Incoming.Studio, Incoming.StudioSource );
    fnAsset( Target.Sprite, Target.SpriteSource, Incoming.Sprite, Incoming.SpriteSource );
    fnAsset( Target.IconSprite, Target.IconSource, Incoming.IconSprite, Incoming.IconSource );

    Target.bDecal = Target.bDecal || Incoming.bDecal;
    Target.bOriginHelper = Target.bOriginHelper || Incoming.bOriginHelper;
}

void OverlayFlag( std::vector<FGDFlag_t> &Flags, FGDFlag_t Incoming )
{
    const auto Existing = std::ranges::find( Flags, Incoming.iBit, &FGDFlag_t::iBit );

    if ( Existing == Flags.end() )
        Flags.push_back( std::move( Incoming ) );
    else
        *Existing = std::move( Incoming );
}

std::size_t EstimatedBytes( const FGDProperty_t &Property )
{
    std::size_t nBytes = sizeof( FGDProperty_t ) + Property.strKey.size() + Property.strType.size() + Property.strExtension.size() + Property.strLabel.size() + Property.strDescription.size() + ( Property.DefaultValue ? Property.DefaultValue->size() : 0 );

    for ( const auto &Choice : Property.Choices )
        nBytes += sizeof( FGDChoice_t ) + Choice.strValue.size() + Choice.strLabel.size() + Choice.strDescription.size();

    for ( const auto &Flag : Property.Flags )
        nBytes += sizeof( FGDFlag_t ) + Flag.strLabel.size() + Flag.strDescription.size();

    return nBytes;
}

std::size_t HintBytes( const FGDClass_t &Definition )
{
    std::size_t nBytes{};

    for ( const auto *pHint : { &Definition.Studio, &Definition.Sprite, &Definition.IconSprite, &Definition.SequenceName, &Definition.Group, &Definition.Shape, &Definition.Particle, &Definition.Instance } )
        if ( *pHint )
            nBytes += ( *pHint )->size();

    for ( const auto *pPath : { &Definition.StudioSource, &Definition.SpriteSource, &Definition.IconSource } )
        nBytes += pPath->native().size() * sizeof( std::filesystem::path::value_type );

    return nBytes;
}

class CReader
{
public:
    CReader( const FGDReadFile &fnReadFile, int nWorldSize, FGDReadMode Mode )
        : m_fnReadFile( fnReadFile ), m_nWorldSize( nWorldSize ), m_bEditor( Mode != FGDReadMode::Validate ), m_bJack( Mode == FGDReadMode::Jack )
    {
    }

    FGDCatalog_t Read( std::span<const std::filesystem::path> Roots )
    {
        for ( const auto &Root : Roots )
        {
            m_RootClasses.clear();
            std::set<std::filesystem::path> Seen;
            const auto Path = Root.lexically_normal();
            Load( Path, { Path, 1, 1 }, Seen, 0 );
        }

        if ( m_IncludeError && m_Catalog.Classes.empty() )
            throw FGDFailure_t{ *m_IncludeError };

        m_State.resize( m_Catalog.Classes.size() );
        m_InheritanceDepth.resize( m_Catalog.Classes.size() );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Catalog.Classes.size(); ++iLoopIndex )
            Resolve( iLoopIndex, 0 );

        return std::move( m_Catalog );
    }

private:
    using SourceSet = std::set<std::filesystem::path>;
    using Index = std::map<string, std::size_t, std::less<>>;
    enum class Visit
    {
        Unvisited,
        Active,
        Done
    };

    struct ClassBinding_t
    {
        optional<std::size_t> Base;
        optional<std::size_t> Entity;
    };

    void Warn( const FGDLocation_t &Location, string strMessage )
    {
        m_Preserve.insert( Location.File );

        if ( m_Catalog.Diagnostics.size() < MAX_WARNINGS )
            m_Catalog.Diagnostics.push_back( { Location, std::move( strMessage ) } );
        else if ( m_Catalog.Diagnostics.size() == MAX_WARNINGS )
            m_Catalog.Diagnostics.push_back( { Location, "Additional FGD diagnostics were omitted after the limit." } );
    }

    void IncludeError( const FGDLocation_t &Site, string strMessage )
    {
        if ( !m_bJack )
            Fail( Site, std::move( strMessage ) );

        if ( !m_IncludeError )
            m_IncludeError = FGDDiagnostic_t{ Site, strMessage };

        Warn( Site, std::move( strMessage ) + " Definitions from this include may be missing." );
    }

    void Load( const std::filesystem::path &File, const FGDLocation_t &Site, SourceSet &Seen, std::size_t iDepth, bool bStrict = false )
    {
        if ( File.empty() )
            Fail( Site, "An FGD source path is empty." );

        if ( m_Active.contains( File ) )
            return IncludeError( Site, "FGD include cycle reaches " + File.generic_string() + '.' );

        if ( Seen.contains( File ) )
            return;

        if ( iDepth > MAX_INCLUDE_DEPTH || ++m_nSourceCount > MAX_SOURCES )
            Fail( Site, "FGD includes exceed the source or nesting limit." );

        optional<string> BytesValue;

        try
        {
            if ( m_fnReadFile )
                BytesValue = m_fnReadFile( File );
        }
        catch ( const std::exception & )
        {
            BytesValue.reset();
        }

        if ( !BytesValue )
        {
            const auto strMessage = "Could not read the FGD source " + File.generic_string() + '.';

            if ( !iDepth )
                Fail( Site, strMessage );

            return IncludeError( Site, strMessage );
        }

        if ( BytesValue->size() > MAX_SOURCE_BYTES || BytesValue->size() > MAX_CATALOG_BYTES - m_nSourceBytes )
            Fail( Site, "The FGD source or include set exceeds the byte limit." );

        m_nSourceBytes += BytesValue->size();
        m_Active.insert( File );
        CSource SourceValue( File, *BytesValue );

        while ( !SourceValue.At( TokenKind::End ) )
        {
            const auto Location = SourceValue.Location();
            const bool bDirective = SourceValue.Take( TokenKind::Directive );
            const auto strDirective = Folded( SourceValue.Word( "Expected an FGD class or include directive." ) );

            if ( strDirective == "autovisgroups" || strDirective == "autovisgroup" )
            {
                AutoGroups( SourceValue );
            }
            else if ( !bDirective )
            {
                Fail( Location, "Expected an FGD class or include directive." );
            }
            else if ( strDirective == "include" )
            {
                auto strName = SourceValue.Quoted( "Expected a quoted FGD include path." );

                if ( strName.empty() )
                    Fail( Location, "An FGD include path is empty." );

                std::replace( strName.begin(), strName.end(), '\\', '/' );
                const auto Included = ( File.parent_path() / std::filesystem::path( strName ) ).lexically_normal();
                Load( Included, Location, Seen, iDepth + 1, bStrict );
            }
            else if ( strDirective == "syntax" )
            {
                const auto strSyntax = Folded( SourceValue.ReadValue() );

                if ( strSyntax != "strict" && strSyntax != "default" )
                    Warn( Location, "Unknown FGD syntax " + strSyntax + ". Keeping the current mode." );
                else
                    bStrict = strSyntax == "strict";
            }
            else if ( strDirective == "mapsize" )
            {
                SourceValue.Expect( TokenKind::Open, "Expected '(' after @mapsize." );
                const auto iLow = SourceValue.Numeric<int>( "Expected the lower @mapsize coordinate." );

                if ( m_bEditor && SourceValue.Take( TokenKind::Close ) )
                {
                    Warn( Location, "Ignoring incomplete @mapsize. Specify both the lower and upper coordinates." );
                    continue;
                }

                SourceValue.Expect( TokenKind::Comma, "Expected ',' between @mapsize coordinates." );
                const auto iHigh = SourceValue.Numeric<int>( "Expected the upper @mapsize coordinate." );
                SourceValue.Expect( TokenKind::Close, "Expected ')' after @mapsize." );

                if ( iHigh <= iLow )
                    Fail( Location, "The @mapsize range must increase." );

                const auto nSize = std::int64_t( iHigh ) - iLow;
                m_Catalog.nRequiredWorldSize = std::max( m_Catalog.nRequiredWorldSize, nSize );

                if ( nSize > m_nWorldSize )
                    Warn( Location, "FGD @mapsize requires a world size of " + std::to_string( nSize ) +
                                        " or larger. This profile uses " + std::to_string( m_nWorldSize ) + '.' );
            }
            else
            {
                FGDClassKind KindValue;

                if ( strDirective == "baseclass" || strDirective == "groupclass" )
                    KindValue = FGDClassKind::Base;
                else if ( strDirective == "pointclass" )
                    KindValue = FGDClassKind::Point;
                else if ( strDirective == "solidclass" || strDirective == "worldclass" )
                    KindValue = FGDClassKind::Solid;
                else
                {
                    if ( !m_bJack || ( !SourceValue.NextDirective() && m_Catalog.Classes.empty() ) )
                        Fail( Location, "Unsupported FGD directive @" + strDirective + '.' );

                    Warn( Location, "Skipped unsupported FGD directive @" + strDirective + '.' );
                    continue;
                }

                FGDClass_t Definition;

                try
                {
                    Definition = Declaration( SourceValue, KindValue, Location, bStrict );
                }
                catch ( const FGDFailure_t &Failure )
                {
                    if ( !m_bJack || !Failure.bSyntax || ( !SourceValue.NextDirective() && m_Catalog.Classes.empty() ) )
                        throw;

                    Warn( Failure.Diagnostic.Location, Failure.Diagnostic.strMessage + " Could not identify the class. Skipped this declaration." );
                    continue;
                }

                if ( strDirective == "groupclass" )
                {
                    if ( ++m_nDeclarationCount > MAX_DECLARATIONS )
                        Fail( Location, "The FGD class count exceeds the limit." );

                    m_Catalog.ClassGroups.push_back( std::move( Definition ) );
                    continue;
                }

                if ( strDirective == "worldclass" && !Equivalent( Definition.strName, "worldspawn" ) )
                {
                    Warn( Location, "Using world class " + Definition.strName + " for worldspawn." );
                    Definition.strName = "worldspawn";
                }

                AddClass( std::move( Definition ) );
            }
        }

        // Peter: Keep unsupported syntax and original arguments available even
        // after includes close. Share one bounded input per file across copies
        // of the catalog, without copying it into every derived class or map.
        if ( m_Preserve.contains( File ) && !m_Catalog.ExtensionSources.contains( File ) )
            m_Catalog.ExtensionSources.emplace( File, std::make_shared<const string>( std::move( *BytesValue ) ) );

        m_Active.erase( File );
        Seen.insert( File );
    }

    void AutoGroups( CSource &Source )
    {
        Source.Expect( TokenKind::Equal, "Expected '=' after autovisgroups." );
        const auto strParent = Source.Quoted( "Expected a quoted Auto VisGroup parent." );
        Source.Expect( TokenKind::List, "Expected '[' after the Auto VisGroup parent." );

        while ( !Source.Take( TokenKind::EndList ) )
        {
            FGDAutoGroup_t Group;
            const auto strName = Source.Quoted( "Expected an Auto VisGroup name or ']'." );
            Group.strPath = Equivalent( strParent, "Auto" ) ? strName : strParent + '/' + strName;

            if ( strParent.empty() || strName.empty() || Equivalent( Group.strPath, "Auto" ) ||
                 Group.strPath.size() > 256 || Group.strPath.front() == '/' ||
                 Group.strPath.back() == '/' || Group.strPath.find( "//" ) != string::npos ||
                 std::ranges::count( Group.strPath, '/' ) >= 8 || m_Catalog.AutoGroups.size() >= 512 )
                Source.Error( "Invalid Auto VisGroup path or excessive group count." );

            Source.Expect( TokenKind::List, "Expected '[' before Auto VisGroup rules." );

            while ( !Source.Take( TokenKind::EndList ) )
            {
                const auto Location = Source.Location();
                auto strRule = Folded( Source.Quoted( "Expected a quoted Auto VisGroup rule or ']'." ) );

                if ( strRule == "@replace" && !Group.bReplace && Group.Rules.empty() )
                {
                    Group.bReplace = true;
                    continue;
                }

                FGDAutoRule_t Rule;
                const auto iColon = strRule.find( ':' );

                if ( iColon != string::npos )
                {
                    const auto strKind = strRule.substr( 0, iColon );
                    strRule.erase( 0, iColon + 1 );

                    if ( strKind == "texture" )
                        Rule.Match = FGDAutoMatch::Texture;
                    else if ( strKind == "worldtexture" )
                        Rule.Match = FGDAutoMatch::WorldTexture;
                    else if ( strKind == "type" )
                        Rule.Match = FGDAutoMatch::Type;
                    else if ( strKind != "class" )
                        Fail( Location, "Unknown Auto VisGroup rule type." );
                }

                if ( Rule.Match == FGDAutoMatch::Type && strRule != "point" && strRule != "brush" && strRule != "world" )
                    Fail( Location, "Expected type:point, type:brush or type:world." );

                if ( strRule.empty() || strRule == "@replace" || strRule.size() > 256 || ++m_nAutoRules > MAX_DECLARATIONS )
                    Fail( Location, "Invalid Auto VisGroup rule or excessive rule count." );

                Rule.bPrefix = strRule.ends_with( '*' );

                if ( Rule.bPrefix )
                    strRule.pop_back();

                Rule.strValue = std::move( strRule );
                Group.Rules.push_back( std::move( Rule ) );
            }

            m_Catalog.AutoGroups.push_back( std::move( Group ) );
        }
    }

    void AddClass( FGDClass_t Definition )
    {
        if ( ++m_nDeclarationCount > MAX_DECLARATIONS )
            Fail( Definition.Location, "The FGD class count exceeds the limit." );

        auto &BindingValue = m_Bindings[Folded( Definition.strName )];
        auto &Slot = Definition.KindValue == FGDClassKind::Base ? BindingValue.Base : BindingValue.Entity;

        if ( !Slot )
        {
            Slot = m_Catalog.Classes.size();
            m_Catalog.Classes.push_back( std::move( Definition ) );
        }
        else
        {
            const auto &Previous = m_Catalog.Classes[*Slot].Location;

            if ( Previous.File == Definition.Location.File )
            {
                Warn( Definition.Location, "Duplicate FGD class " + Definition.strName + " keeps its first declaration at line " + std::to_string( Previous.iLine ) + '.' );
                return;
            }

            Warn( Definition.Location, "FGD class " + Definition.strName + " replaces its declaration in " +
                                           Previous.File.generic_string() + " at line " + std::to_string( Previous.iLine ) + '.' );
            m_Catalog.Classes[*Slot] = std::move( Definition );
        }

        if ( m_bJack )
        {
            // Peter: J.A.C.K. looks up bases as it reads each profile file. Includes
            // share the current scope, but a second game data file starts a new one.
            m_State.resize( m_Catalog.Classes.size() );
            m_InheritanceDepth.resize( m_Catalog.Classes.size() );
            m_State[*Slot] = Visit::Unvisited;
            m_InheritanceDepth[*Slot] = 0;
            Resolve( *Slot, 0 );

            const auto &Resolved = m_Catalog.Classes[*Slot];
            auto &Local = m_RootClasses[Resolved.strName];
            ( Resolved.KindValue == FGDClassKind::Base ? Local.Base : Local.Entity ) = *Slot;
        }
    }

    FGDClass_t Declaration( CSource &SourceValue, FGDClassKind KindValue, const FGDLocation_t &Location, bool bStrict )
    {
        FGDClass_t ResultValue;
        ResultValue.KindValue = KindValue;
        ResultValue.bStrict = bStrict;
        ResultValue.Location = Location;

        while ( !SourceValue.Take( TokenKind::Equal ) )
            Helper( SourceValue, ResultValue );

        ResultValue.strName = SourceValue.Identifier( "Expected an FGD classname after '='." );
        ResultValue.strTitle = OptionalField( SourceValue ).value_or( "" );
        ResultValue.strDescription = OptionalField( SourceValue ).value_or( "" );

        // Peter: A new directive is an unambiguous boundary. Leave it for Load
        // so an omitted property list cannot consume the next declaration.
        if ( m_bEditor && SourceValue.At( TokenKind::Directive ) )
        {
            Warn( Location, "Missing property list for " + ResultValue.strName + ". Keeping the class without local properties." );

            return ResultValue;
        }

        SourceValue.Expect( TokenKind::List, "Expected '[' before FGD properties." );

        if ( SourceValue.Take( TokenKind::EndList ) )
        {
            const auto Site = SourceValue.Location();

            if ( ( bStrict && !m_bEditor ) || !SourceValue.Take( TokenKind::List ) )
                return ResultValue;

            if ( !SourceValue.PropertyKeyReady() )
                Fail( Site, "Expected a property after the empty FGD property list." );

            Warn( Site, "FGD class " + ResultValue.strName + " has an extra empty list. Using the following properties." );
        }

        std::set<string> Keys;

        while ( !SourceValue.Take( TokenKind::EndList ) )
        {
            const auto Site = SourceValue.Location();

            if ( m_bEditor && SourceValue.At( TokenKind::Directive ) )
            {
                Warn( Site, "Missing ']' after " + ResultValue.strName + ". Keeping the preceding properties." );
                break;
            }

            FGDProperty_t Field;

            try
            {
                Field = Property( SourceValue, bStrict );
            }
            catch ( const FGDFailure_t &Failure )
            {
                if ( !m_bJack || !Failure.bSyntax )
                    throw;

                SourceValue.NextDirective();
                Warn( Failure.Diagnostic.Location, Failure.Diagnostic.strMessage + " Kept the preceding fields of " + ResultValue.strName + ". Check the rest of the property list." );
                break;
            }

            if ( !Keys.insert( Folded( Field.strKey ) ).second )
                Warn( Site, "A later FGD declaration of " + Field.strKey + " takes precedence." );

            if ( Folded( Field.strKey ) == "origin" && Folded( Field.strType ) == "origin" )
                ResultValue.bOriginHelper = true;

            ResultValue.Properties.push_back( std::move( Field ) );
        }

        return ResultValue;
    }

    optional<Vec3> ReadVector( CSource &SourceValue )
    {
        Vec3 Value;

        for ( auto *pChannel : { &Value.dblX, &Value.dblY, &Value.dblZ } )
        {
            if ( m_bEditor && !SourceValue.ValueReady() )
                return {};

            const auto Number = ParseFiniteNumber<double>( SourceValue.ReadValue() );

            if ( !Number )
                return {};

            *pChannel = *Number;
        }

        return Value;
    }

    void Helper( CSource &SourceValue, FGDClass_t &Definition )
    {
        const auto Location = SourceValue.Location();
        const auto strName = Folded( SourceValue.Word( "Expected an FGD class helper or '='." ) );
        SourceValue.Expect( TokenKind::Open, "Expected '(' after an FGD class helper." );

        if ( strName == "particle" || strName == "instance" || strName == "shape" || strName == "bobparms" )
            m_Preserve.insert( Location.File );

        if ( strName == "base" )
        {
            while ( !SourceValue.At( TokenKind::Close ) )
            {
                if ( Definition.Bases.size() >= MAX_BASES )
                    Fail( Location, "An FGD class has too many base classes." );

                if ( m_bEditor && SourceValue.Take( TokenKind::Comma ) )
                {
                    Warn( Location, "Ignoring an empty base name." );
                    continue;
                }

                Definition.Bases.push_back( SourceValue.Identifier( "Expected a base classname." ) );

                if ( !SourceValue.Take( TokenKind::Comma ) && Definition.bStrict && !m_bEditor )
                    break;
            }
        }
        else if ( strName == "flags" )
        {
            constexpr string_view NAMES[] = { "angle", "light", "path", "radius", "alpha", "flare", "spline", "noscale", "eccentricfix" };
            static_assert( std::size( NAMES ) == static_cast<std::size_t>( FGDClassFlag::Count ) );

            while ( !SourceValue.At( TokenKind::Close ) )
            {
                const auto Site = SourceValue.Location();
                const auto strFlag = SourceValue.ReadValue();
                const auto Found = std::ranges::find( NAMES, Folded( strFlag ) );

                if ( Folded( strFlag ) == "spline" || Folded( strFlag ) == "eccentricfix" )
                    m_Preserve.insert( Location.File );

                if ( Found == std::end( NAMES ) )
                    Warn( Site, "Unknown FGD class flag " + strFlag + '.' );
                else
                    Definition.EditorFlags.set( Found - std::begin( NAMES ) );

                SourceValue.Take( TokenKind::Comma );
            }
        }
        else if ( strName == "offset" )
        {
            if ( const auto Offset = ReadVector( SourceValue ); Offset && SourceValue.At( TokenKind::Close ) )
                Definition.Offset = *Offset;
            else if ( m_bEditor )
            {
                Warn( Location, "Ignoring an invalid placement offset. Supply three finite coordinates." );
                SourceValue.SkipHelper( Location );

                return;
            }
            else
                Fail( Location, "Expected three finite coordinates in the FGD vector." );
        }
        else if ( strName == "node" )
        {
            Definition.bNode = true;

            if ( m_bEditor && !SourceValue.At( TokenKind::Close ) )
            {
                Warn( Location, "Ignoring extra node helper arguments." );
                SourceValue.SkipHelper( Location );

                return;
            }
        }
        else if ( strName == "group" || strName == "shape" || strName == "particle" || strName == "instance" )
        {
            const bool bOptional = strName == "particle" || strName == "instance" || ( m_bEditor && strName == "shape" );
            auto strValue = bOptional && SourceValue.At( TokenKind::Close ) ? string{} : SourceValue.ReadValue();

            if ( m_bEditor && strName == "shape" && ( strValue.empty() || !SourceValue.At( TokenKind::Close ) ) )
            {
                Warn( Location, "Ignoring invalid shape helper. Supply a single shape name." );
                SourceValue.SkipHelper( Location );

                return;
            }

            if ( strName == "group" )
                Definition.Group = std::move( strValue );
            else if ( strName == "particle" )
                Definition.Particle = std::move( strValue );
            else if ( strName == "instance" )
                Definition.Instance = std::move( strValue );
            else
                Definition.Shape = std::move( strValue );
        }
        else if ( strName == "size" || strName == "bobparms" )
        {
            const auto First = ReadVector( SourceValue );
            const bool bPair = SourceValue.Take( TokenKind::Comma );
            const auto Second = bPair ? ReadVector( SourceValue ) : optional<Vec3>{};

            if ( !First || ( bPair && !Second ) || !SourceValue.At( TokenKind::Close ) )
            {
                if ( !m_bEditor )
                    Fail( Location, "Expected three finite coordinates in the FGD vector." );

                Warn( Location, "Ignoring invalid " + strName + ". Use one or two vectors of three finite coordinates." );
                SourceValue.SkipHelper( Location );

                return;
            }

            if ( strName == "bobparms" )
            {
                Definition.BobParameters = First;
                Definition.AlternateBobParameters = Second;
                SourceValue.Take( TokenKind::Close );

                return;
            }

            const auto Bounds = Second ? Bounds_t{ *First, *Second } : Bounds_t{ *First * -0.5, *First * 0.5 };
            const auto vecExtent = Bounds.vecMaxs - Bounds.vecMins;

            if ( !IsFinite( vecExtent ) || vecExtent.dblX < 0 || vecExtent.dblY < 0 || vecExtent.dblZ < 0 || vecExtent == Vec3{} )
            {
                if ( !m_bJack )
                    Fail( Location, "FGD size bounds must increase along each axis." );

                Warn( Location, "Invalid FGD size. Using inherited or default bounds for picking." );
            }
            else if ( vecExtent.dblX == 0 || vecExtent.dblY == 0 || vecExtent.dblZ == 0 )
            {
                if ( Definition.bStrict && !m_bEditor )
                    Fail( Location, "FGD size bounds must increase along each axis." );

                Warn( Location, "Flat FGD size. Using inherited or default bounds for picking." );
            }
            else
            {
                Definition.Bounds = Bounds;
            }
        }
        else if ( strName == "color" )
        {
            const auto Value = ReadVector( SourceValue );

            if ( !Value || !SourceValue.At( TokenKind::Close ) )
            {
                if ( !m_bJack )
                    Fail( Location, "FGD colors need finite channels from 0 to 255." );

                Warn( Location, "Ignoring invalid color. Supply three finite channels from 0 to 255." );
                SourceValue.SkipHelper( Location );

                return;
            }

            const std::array Channels{ Value->dblX, Value->dblY, Value->dblZ };
            const bool bFractional = std::ranges::any_of( Channels, []( double dblChannel )
                                                          {
                                                              return std::trunc( dblChannel ) != dblChannel;
                                                          } );

            // Peter: Fractional colors in older definitions use the unit interval.
            // Keep ordinary integer triples such as (0 1 0) in byte units.
            const auto [dblMin, dblMax] = std::ranges::minmax( Channels );

            if ( dblMin < 0 || dblMax > 255 )
            {
                if ( !m_bEditor )
                    Fail( Location, "FGD colors need channels from 0 to 255." );

                Warn( Location, "Ignoring an out-of-range FGD display color. Use channels from 0 to 255." );
            }
            else
            {
                const double dblScale = bFractional && dblMax <= 1 ? 255.0 : 1.0;
                std::array<std::uint8_t, 3> Color{};

                for ( std::size_t i = 0; i < Color.size(); ++i )
                    Color[i] = static_cast<std::uint8_t>( std::lround( Channels[i] * dblScale ) );

                Definition.Color = Color;
            }
        }
        else if ( strName == "studio" || strName == "model" || strName == "sprite" || strName == "iconsprite" )
        {
            auto strPath = SourceValue.At( TokenKind::Close ) ? string{} : SourceValue.ReadValue();

            // Peter: TrenchBroom's HalfLife.fgd wraps literal model paths in
            // an object. Never send an expression delimiter to the asset loader.
            if ( strName == "model" && strPath.starts_with( '{' ) )
            {
                if ( strPath != "{" || !SourceValue.ValueReady() || SourceValue.ReadValue() != "path" ||
                     !SourceValue.Take( TokenKind::Colon ) || !SourceValue.At( TokenKind::Quoted ) )
                {
                    Warn( Location, "Model expression has no fixed path. Keeping the inherited display or class bounds." );
                    SourceValue.SkipHelper( Location );

                    return;
                }

                strPath = SourceValue.ReadValue();

                if ( SourceValue.Take( TokenKind::Comma ) && SourceValue.ValueReady() && SourceValue.ReadValue() == "skin" &&
                     SourceValue.Take( TokenKind::Colon ) && SourceValue.ValueReady() )
                {
                    if ( const auto Skin = ParseFiniteNumber<int>( SourceValue.ReadValue() ) )
                        Definition.Skin = *Skin;
                    else
                        Warn( Location, "Model skin needs a fixed integer index." );
                }

                if ( SourceValue.At( TokenKind::Word ) && SourceValue.ReadValue() != "}" )
                    Warn( Location, "Expected '}' after the model path." );
            }

            const bool bStudio = strName == "studio" || strName == "model";
            auto &Target = bStudio ? Definition.Studio : strName == "sprite" ? Definition.Sprite
                                                                             : Definition.IconSprite;
            Target = std::move( strPath );
            auto &Owner = bStudio ? Definition.StudioSource : strName == "sprite" ? Definition.SpriteSource
                                                                                  : Definition.IconSource;
            Owner = Location.File;
            Definition.VisualHelper = bStudio ? FGDVisualHelper::Studio : strName == "sprite" ? FGDVisualHelper::Sprite
                                                                                              : FGDVisualHelper::IconSprite;

            if ( !SourceValue.At( TokenKind::Close ) )
            {
                Warn( Location, "Extra " + strName + " helper arguments ignored." );
                SourceValue.SkipHelper( Location );

                return;
            }
        }
        else if ( strName == "sequence" || strName == "body" || strName == "skin" )
        {
            if ( !SourceValue.At( TokenKind::Close ) )
            {
                const auto strRaw = SourceValue.ReadValue();
                auto strNumber = string_view( strRaw );

                if ( strNumber.starts_with( '+' ) )
                    strNumber.remove_prefix( 1 );

                int iIndex{};
                const auto Parsed = std::from_chars( strNumber.data(), strNumber.data() + strNumber.size(), iIndex );

                if ( Parsed.ec == std::errc{} && Parsed.ptr == strNumber.data() + strNumber.size() )
                {
                    ( strName == "sequence" ? Definition.Sequence : strName == "body" ? Definition.Body
                                                                                      : Definition.Skin ) = iIndex;

                    if ( strName == "sequence" )
                        Definition.SequenceName.reset();
                }
                else if ( strName == "sequence" && !strRaw.empty() )
                {
                    Definition.SequenceName = strRaw;
                    Definition.Sequence.reset();
                }
                else
                {
                    Warn( Location, "The studio " + strName + " helper needs an integer index." );
                }
            }
        }
        else if ( strName == "origin" )
        {
            if ( SourceValue.At( TokenKind::Close ) || Folded( SourceValue.ReadValue() ) == "origin" )
                Definition.bOriginHelper = true;
            else
                Warn( Location, "A named origin helper does not define the brush pivot. Use origin() or a typed origin field." );

            if ( !SourceValue.At( TokenKind::Close ) )
                Warn( Location, "Extra origin helper arguments ignored." );

            SourceValue.SkipHelper( Location );

            return;
        }
        else if ( strName == "decal" )
        {
            Definition.bDecal = true;

            if ( !SourceValue.At( TokenKind::Close ) && ( Folded( SourceValue.ReadValue() ) != "texture" || !SourceValue.At( TokenKind::Close ) ) )
                Warn( Location, "Unrecognized decal helper arguments. The texture property determines the decal." );

            SourceValue.SkipHelper( Location );

            return;
        }
        else
        {
            SourceValue.SkipHelper( Location );
            Warn( Location, "Unsupported FGD class helper " + strName + " was ignored." );

            return;
        }

        SourceValue.Expect( TokenKind::Close, "Expected ')' after FGD class helper arguments." );
    }

    optional<string> OptionalField( CSource &SourceValue, bool bAllowVector = false )
    {
        if ( !SourceValue.Take( TokenKind::Colon ) || !SourceValue.ValueReady() )
            return {};

        if ( !bAllowVector || !SourceValue.At( TokenKind::Word ) )
            return SourceValue.ReadValue();

        const auto Site = SourceValue.Location();
        auto strValue = SourceValue.ReadValue();

        if ( ParseFiniteNumber<double>( strValue ) )
        {
            for ( int i = 1; i < 4 && SourceValue.NumericComponent() && SourceValue.Location().iLine == Site.iLine; ++i )
            {
                const auto strNext = SourceValue.ReadValue();

                if ( strNext.size() >= MAX_TEXT_BYTES - strValue.size() )
                    Fail( Site, "The joined FGD text exceeds the size limit." );

                strValue += ' ' + strNext;
            }
        }

        return strValue;
    }

    void PropertyType( CSource &SourceValue, FGDProperty_t &Field )
    {
        SourceValue.Expect( TokenKind::Open, "Expected '(' before the FGD property type." );

        if ( m_bEditor && SourceValue.At( TokenKind::Close ) )
        {
            Warn( SourceValue.Location(), "Empty type for " + Field.strKey + ". Treating it as text." );
            SourceValue.Take( TokenKind::Close );
            Field.strType = "string";

            return;
        }

        Field.strType = SourceValue.Identifier( "Expected an FGD property type." );

        if ( SourceValue.Take( TokenKind::Colon ) )
        {
            Field.strExtension = Folded( SourceValue.ReadValue() );

            if ( Field.strExtension.starts_with( '.' ) )
                Field.strExtension.erase( 0, 1 );

            const auto strType = Folded( Field.strType );

            if ( Field.strExtension.empty() || Field.strExtension.size() > 32 ||
                 Field.strExtension.find_first_not_of( "abcdefghijklmnopqrstuvwxyz0123456789_-" ) != string::npos )
                SourceValue.Error( "Expected a file extension after the property type." );

            if ( strType != "studio" && strType != "model" && strType != "sprite" && strType != "sound" &&
                 strType != "script" && strType != "string" && strType != "file" && strType != "effect" &&
                 strType != "particle" && strType != "instance" && strType != "shader" &&
                 strType != "soundfile" && strType != "soundscript" && strType != "soundscape" && strType != "texture" )
                Warn( SourceValue.Location(), "Unsupported asset extension for " + Field.strKey + ". The stored value remains editable." );
        }

        SourceValue.Expect( TokenKind::Close, "Expected ')' after the FGD property type." );
    }

    FGDProperty_t Property( CSource &SourceValue, bool bStrict )
    {
        if ( ++m_nPropertyCount > MAX_PROPERTIES )
            Fail( SourceValue.Location(), "The FGD property count exceeds the limit." );

        FGDProperty_t ResultValue;
        ResultValue.strKey = SourceValue.PropertyKey();

        if ( ( !bStrict || m_bEditor ) && SourceValue.At( TokenKind::Colon ) )
        {
            const auto Site = SourceValue.Location();
            SourceValue.Take( TokenKind::Colon );
            ResultValue.strLabel = SourceValue.Quoted( "Expected a quoted label for an untyped FGD property." );
            ResultValue.strType = "string";
            if ( m_bJack && Equivalent( ResultValue.strKey, "readonly" ) )
                Warn( Site, "J.A.C.K. treats readonly as a separate editable key. Its label and default belong to that key." );
            else
                Warn( Site, "FGD property " + ResultValue.strKey + " has no type. Treating it as text." );
        }
        else
        {
            PropertyType( SourceValue, ResultValue );
            const auto Hint = SourceValue.Location();

            // Peter: The GoldSrc editor starts a second, untyped key here. Its
            // property dialog and saved JMF both expose the literal key readonly.
            if ( !m_bJack && SourceValue.TakeReadOnlyHint() )
                Warn( Hint, "Reading readonly as an extended FGD property modifier on " + ResultValue.strKey + '.' );

            ResultValue.strLabel = OptionalField( SourceValue ).value_or( "" );
        }

        ResultValue.DefaultValue = OptionalField( SourceValue, m_bEditor );
        ResultValue.strDescription = OptionalField( SourceValue ).value_or( "" );

        if ( SourceValue.Take( TokenKind::Equal ) )
            Options( SourceValue, ResultValue, bStrict );

        return ResultValue;
    }

    void Options( CSource &SourceValue, FGDProperty_t &Property, bool bStrict )
    {
        const bool bFlags = Equivalent( Property.strType, "flags" );

        if ( !bFlags && !Equivalent( Property.strType, "choices" ) && !Equivalent( Property.strType, "integer" ) &&
             !Equivalent( Property.strType, "float" ) && !m_bEditor )
            SourceValue.Error( "Only FGD choices and flags may have an option list." );

        SourceValue.Expect( TokenKind::List, "Expected '[' before the FGD option list." );
        Index Choices;

        while ( !SourceValue.Take( TokenKind::EndList ) )
        {
            const auto Location = SourceValue.Location();

            if ( ++m_nOptionCount > MAX_OPTIONS )
                Fail( Location, "The FGD option count exceeds the limit." );

            auto strValue = SourceValue.ReadValue();
            SourceValue.Expect( TokenKind::Colon, "Expected ':' before the FGD option label." );
            auto strLabel = SourceValue.ReadValue();

            if ( bFlags )
            {
                const auto Bit = ParseFiniteNumber<std::uint32_t>( strValue );

                const bool bInvalidMask = !Bit || !*Bit || ( bStrict && !std::has_single_bit( *Bit ) );

                if ( ( !m_bEditor && bInvalidMask ) || ( !m_bJack && !Bit ) )
                    Fail( Location, "An FGD flag must use a single unsigned 32-bit mask bit." );

                const auto Selected = OptionalField( SourceValue );
                const auto Checked = Selected ? ParseFiniteNumber<unsigned>( *Selected ) : optional<unsigned>{ 0 };

                if ( !Checked || *Checked > 1 )
                {
                    if ( !m_bEditor )
                        Fail( Location, "An FGD flag default must be 0 or 1." );

                    Warn( Location, "Invalid default for flag " + strValue + " in " + Property.strKey + ". Leaving it unchecked." );
                }

                auto strDescription = OptionalField( SourceValue ).value_or( "" );

                if ( !Bit )
                {
                    Warn( Location, "Invalid flag mask " + strValue + " for " + strLabel + " in " + Property.strKey + ". Supply an unsigned 32-bit mask." );
                    continue;
                }

                if ( !*Bit )
                {
                    Warn( Location, "Ignoring zero mask " + strLabel + " in " + Property.strKey + ". It has no selectable bits." );
                    continue;
                }

                if ( !std::has_single_bit( *Bit ) )
                    Warn( Location, "Combined flag mask " + strValue + " in " + Property.strKey + " changes several bits together." );

                OverlayFlag( Property.Flags, { *Bit, std::move( strLabel ), Checked == 1u, std::move( strDescription ) } );
            }
            else
            {
                auto strDescription = OptionalField( SourceValue ).value_or( "" );
                const auto [Slot, bInserted] = Choices.try_emplace( strValue, Property.Choices.size() );
                FGDChoice_t Choice{ std::move( strValue ), std::move( strLabel ), std::move( strDescription ) };

                // Peter: SmartEdit lists every alias for a choice value and
                // resolves a stored key to the first label in declaration order.
                if ( bInserted || m_bJack )
                    Property.Choices.push_back( std::move( Choice ) );
                else
                    Property.Choices[Slot->second] = std::move( Choice );
            }
        }
    }

    void ChargeInheritance( std::size_t iCost, const FGDLocation_t &Location )
    {
        if ( iCost > MAX_RESOLVED_BYTES - m_nResolvedBytes )
            Fail( Location, "Resolved FGD declarations exceed the inheritance budget." );

        m_nResolvedBytes += iCost;
    }

    void OverlayProperty( std::vector<FGDProperty_t> &Properties, Index &Indexes,
                          const FGDProperty_t &Incoming, const FGDLocation_t &Location, bool bInherited )
    {
        ChargeInheritance( EstimatedBytes( Incoming ), Location );
        const auto [Slot, bInserted] = Indexes.try_emplace( m_bJack ? Incoming.strKey : Folded( Incoming.strKey ), Properties.size() );

        if ( bInserted )
        {
            Properties.push_back( Incoming );

            return;
        }

        auto &Current = Properties[Slot->second];

        if ( Equivalent( Current.strType, "flags" ) && Equivalent( Incoming.strType, "flags" ) )
        {
            auto Merged = std::move( Current.Flags );

            for ( auto Flag : Incoming.Flags )
            {
                if ( m_bJack )
                {
                    const auto Earlier = std::ranges::find( Merged, Flag.iBit, &FGDFlag_t::iBit );

                    if ( Earlier != Merged.end() )
                        Flag.bEnabledByDefault |= Earlier->bEnabledByDefault;
                }

                OverlayFlag( Merged, std::move( Flag ) );
            }

            Current = Incoming;
            Current.Flags = std::move( Merged );
        }
        else if ( m_bJack && bInherited )
        {
            // Peter: Each base contributes a row. A local override replaces the
            // first matching row. The last stored value drives both SmartEdit rows.
            Properties.push_back( Incoming );
        }
        else
        {
            Current = Incoming;
        }
    }

    void Resolve( std::size_t iIndex, std::size_t iDepth )
    {
        if ( m_State[iIndex] == Visit::Done )
            return;

        auto &Definition = m_Catalog.Classes[iIndex];

        if ( m_State[iIndex] == Visit::Active )
            Fail( Definition.Location, "FGD inheritance cycle reaches " + Definition.strName + '.' );

        if ( iDepth > MAX_INHERITANCE_DEPTH )
            Fail( Definition.Location, "FGD inheritance exceeds the nesting limit." );

        m_State[iIndex] = Visit::Active;

        FGDClass_t Effective;
        Index PropertyIndex;

        for ( const auto &strBase : Definition.Bases )
        {
            const auto &Classes = m_bJack ? m_RootClasses : m_Bindings;
            const auto Found = Classes.find( m_bJack ? strBase : Folded( strBase ) );

            if ( Found == Classes.end() )
            {
                auto strProblem = "FGD class " + Definition.strName + " has an unknown base named " + strBase + '.';

                if ( Definition.bStrict && !m_bEditor )
                    Fail( Definition.Location, std::move( strProblem ) );

                Warn( Definition.Location, std::move( strProblem ) );
                continue;
            }

            const auto &BindingValue = Found->second;
            const auto iParent = BindingValue.Base ? *BindingValue.Base : *BindingValue.Entity;
            Resolve( iParent, iDepth + 1 );

            if ( m_InheritanceDepth[iParent] == MAX_INHERITANCE_DEPTH )
                Fail( Definition.Location, "FGD inheritance exceeds the nesting limit." );

            m_InheritanceDepth[iIndex] = std::max( m_InheritanceDepth[iIndex], m_InheritanceDepth[iParent] + 1 );
            const auto &Resolved = m_Catalog.Classes[iParent];
            ChargeInheritance( HintBytes( Resolved ), Definition.Location );
            OverlayHints( Effective, Resolved, m_bJack );

            for ( const auto &Property : Resolved.Properties )
                OverlayProperty( Effective.Properties, PropertyIndex, Property, Definition.Location, true );
        }

        ChargeInheritance( HintBytes( Definition ), Definition.Location );
        OverlayHints( Effective, Definition, m_bJack );

        for ( const auto &Property : Definition.Properties )
            OverlayProperty( Effective.Properties, PropertyIndex, Property, Definition.Location, false );

        Definition.EditorFlags = Effective.EditorFlags;
        Definition.Offset = Effective.Offset;
        Definition.Group = std::move( Effective.Group );
        Definition.Shape = std::move( Effective.Shape );
        Definition.Particle = std::move( Effective.Particle );
        Definition.Instance = std::move( Effective.Instance );
        Definition.BobParameters = Effective.BobParameters;
        Definition.AlternateBobParameters = Effective.AlternateBobParameters;
        Definition.bNode = Effective.bNode;
        Definition.Bounds = std::move( Effective.Bounds );
        Definition.Color = std::move( Effective.Color );
        Definition.Studio = std::move( Effective.Studio );
        Definition.Sprite = std::move( Effective.Sprite );
        Definition.IconSprite = std::move( Effective.IconSprite );
        Definition.Sequence = Effective.Sequence;
        Definition.SequenceName = std::move( Effective.SequenceName );
        Definition.Body = Effective.Body;
        Definition.Skin = Effective.Skin;
        Definition.StudioSource = std::move( Effective.StudioSource );
        Definition.SpriteSource = std::move( Effective.SpriteSource );
        Definition.IconSource = std::move( Effective.IconSource );
        Definition.VisualHelper = Effective.VisualHelper;

        // Peter: J.A.C.K. chooses the display after inheritance. Even an
        // empty sprite() binds the entity's model key ahead of a fixed icon.
        if ( m_bJack )
        {
            if ( Definition.Sprite )
                Definition.VisualHelper = FGDVisualHelper::Sprite;
            else if ( Definition.Studio )
                Definition.VisualHelper = FGDVisualHelper::Studio;
        }

        Definition.bDecal = Effective.bDecal;
        Definition.bOriginHelper = Effective.bOriginHelper;
        Definition.Properties = std::move( Effective.Properties );
        m_State[iIndex] = Visit::Done;
    }

    const FGDReadFile &m_fnReadFile;
    int m_nWorldSize;
    bool m_bEditor;
    bool m_bJack;
    optional<FGDDiagnostic_t> m_IncludeError;
    FGDCatalog_t m_Catalog;
    SourceSet m_Active;
    SourceSet m_Preserve;
    std::map<string, ClassBinding_t> m_Bindings;
    std::map<string, ClassBinding_t> m_RootClasses;
    std::vector<Visit> m_State;
    std::vector<std::size_t> m_InheritanceDepth;
    std::size_t m_nSourceCount{};
    std::size_t m_nSourceBytes{};
    std::size_t m_nDeclarationCount{};
    std::size_t m_nAutoRules{};
    std::size_t m_nPropertyCount{};
    std::size_t m_nOptionCount{};
    std::size_t m_nResolvedBytes{};
};

}

string_view FGDValueError( const FGDProperty_t &Field, string_view strValue )
{
    const auto strType = Folded( Field.strType );

    if ( strType == "choices" && !Field.Choices.empty() )
    {
        for ( const auto &Choice : Field.Choices )
            if ( Choice.strValue == strValue )
                return {};

        return "Choose one of the declared values.";
    }

    constexpr string_view SPACE = " \t\n\r";
    strValue.remove_prefix( std::min( strValue.size(), strValue.find_first_not_of( SPACE ) ) );
    strValue = strValue.substr( 0, strValue.find_last_not_of( SPACE ) + 1 );

    if ( strType == "integer" && !ParseFiniteNumber<int>( strValue ) )
        return "Enter a whole number.";

    if ( strType == "float" && !ParseFiniteNumber<double>( strValue ) )
        return "Enter a finite number.";

    if ( strType == "flags" && !Field.Flags.empty() )
    {
        std::uint32_t iMask = 0;

        for ( const auto &Flag : Field.Flags )
            iMask |= Flag.iBit;

        auto Value = ParseFiniteNumber<std::uint32_t>( strValue );

        if ( !Value )
            if ( const auto Signed = ParseFiniteNumber<std::int32_t>( strValue ) )
                Value = std::uint32_t( *Signed );

        if ( !Value || ( *Value & ~iMask ) )
            return "Use only declared flag bits.";
    }

    const bool bColour = strType == "color255" || strType == "color1" || strType == "color" || strType == "color255alpha";

    if ( !bColour && strType != "vector" && strType != "origin" && strType != "angles" && strType != "vecline" )
        return {};

    const int nExpected = strType == "color255alpha" ? 4 : 3;

    for ( int i = 0; i < nExpected; ++i )
    {
        const auto Part = strValue.substr( 0, strValue.find_first_of( SPACE ) );
        const auto Number = ParseFiniteNumber<double>( Part );

        if ( !Number )
            return "Check the number and format of components.";

        if ( bColour && ( *Number < 0 || *Number > ( strType == "color1" ? 1 : 255 ) ) )
            return "A colour channel is out of range.";

        strValue.remove_prefix( Part.size() );
        strValue.remove_prefix( std::min( strValue.size(), strValue.find_first_not_of( SPACE ) ) );
    }

    if ( bColour && Equivalent( Field.strKey, "_light" ) && !strValue.empty() )
    {
        const auto Brightness = ParseFiniteNumber<double>( strValue );

        if ( Brightness && *Brightness >= 0 )
            return {};
    }

    return strValue.empty() ? string_view{} : "Too many components.";
}

std::string_view FGDClass_t::KeyFor( std::string_view strType, std::string_view strDefault ) const
{
    // Peter: J.A.C.K. uses the first typed property unless the class
    // also declares the standard key for that role.
    const FGDProperty_t *pFirst = nullptr;

    for ( const auto &Field : Properties )
    {
        if ( !Equivalent( Field.strType, strType ) )
            continue;

        if ( Equivalent( Field.strKey, strDefault ) )
            return Field.strKey;

        if ( !pFirst )
            pFirst = &Field;
    }

    return pFirst ? std::string_view( pFirst->strKey ) : strDefault;
}

const FGDClass_t *FGDCatalog_t::Find( string_view strName ) const
{
    const FGDClass_t *pBase = nullptr;

    for ( const auto &Definition : Classes )
    {
        if ( Equivalent( Definition.strName, strName ) )
        {
            if ( Definition.KindValue != FGDClassKind::Base )
                return &Definition;

            pBase = &Definition;
        }
    }

    return pBase;
}

FGDReadResult ReadFGDCatalog( std::span<const std::filesystem::path> Roots, const FGDReadFile &fnReadFile, int nWorldSize, FGDReadMode Mode )
{
    try
    {
        return CReader( fnReadFile, nWorldSize, Mode ).Read( Roots );
    }
    catch ( FGDFailure_t &Rejected )
    {
        return std::move( Rejected.Diagnostic );
    }
}

}
