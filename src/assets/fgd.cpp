#include "fgd.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <exception>
#include <map>
#include <set>
#include <type_traits>

namespace pble
{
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

        std::string Folded( std::string_view strValue )
        {
            std::string strResult( strValue );
            std::ranges::transform( strValue, strResult.begin(), Lower );

            return strResult;
        }

        bool Equivalent( std::string_view strLeft, std::string_view strRight )
        {
            return std::ranges::equal( strLeft, strRight, {}, Lower, Lower );
        }

        struct FGDFailure_t
        {
            FGDDiagnostic_t Diagnostic;
        };

        [[noreturn]] void Fail( FGDLocation_t Location, std::string strMessage )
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
            std::string strText;
            std::size_t iLine{};
            std::size_t iColumn{};
        };

        std::optional<TokenKind> Syntax( char iCh )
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

        template <class Value>
        std::optional<Value> Number( std::string_view strToken )
        {
            if ( strToken.starts_with( '+' ) )
            {
                strToken.remove_prefix( 1 );

                if ( strToken.starts_with( '-' ) )
                    return {};
            }

            if ( strToken.empty() )
                return {};

            Value iValue{};
            const auto *pszEnd = strToken.data() + strToken.size();
            const auto Parsed = std::from_chars( strToken.data(), pszEnd, iValue );

            if ( Parsed.ec != std::errc{} || Parsed.ptr != pszEnd )
                return {};

            if constexpr ( std::is_floating_point_v<Value> )
            {
                if ( !std::isfinite( iValue ) )
                    return {};
            }

            return iValue;
        }

        class CSource
        {
        public:
            CSource( const std::filesystem::path &File, std::string_view strText )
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

            void Expect( TokenKind KindValue, std::string strMessage )
            {
                if ( !Take( KindValue ) )
                    Error( std::move( strMessage ) );
            }

            [[noreturn]] void Error( std::string strMessage ) const
            {
                Fail( Location(), std::move( strMessage ) );
            }

            std::string Word( std::string strMessage )
            {
                if ( !At( TokenKind::Word ) )
                    Error( std::move( strMessage ) );

                return Consume();
            }

            std::string Quoted( std::string strMessage )
            {
                if ( !At( TokenKind::Quoted ) )
                    Error( std::move( strMessage ) );

                auto strValue = Consume();

                while ( Take( TokenKind::Plus ) )
                {
                    if ( !At( TokenKind::Quoted ) )
                        Error( "Expected a quoted string after '+'." );

                    if ( m_Token.strText.size() > MAX_TEXT_BYTES - strValue.size() )
                        Error( "The joined FGD text exceeds the size limit." );

                    strValue += Consume();
                }

                return strValue;
            }

            std::string ReadValue()
            {
                if ( At( TokenKind::Quoted ) )
                    return Quoted( "Expected an FGD text value." );

                if ( Take( TokenKind::Plus ) )
                    return '+' + Word( "Expected a number after '+'." );

                return Word( "Expected an FGD value." );
            }

            template <class Value>
            Value Numeric( std::string strMessage )
            {
                const auto Start = Location();
                const auto Parsed = Number<Value>( ReadValue() );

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
                        Fail( Start, "Unterminated FGD helper arguments." );

                    if ( At( TokenKind::Open ) && ++iDepth > MAX_INCLUDE_DEPTH )
                        Error( "FGD helper nesting exceeds the limit." );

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
                    Error( "Invalid control character in FGD text." );

                if ( m_Token.strText.size() >= MAX_TEXT_BYTES )
                    Error( "The FGD token exceeds the size limit." );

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
                        Error( "Unterminated FGD quoted string." );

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

            std::string Consume()
            {
                auto strValue = std::move( m_Token.strText );
                Advance();

                return strValue;
            }

            const std::filesystem::path &m_File;
            std::string_view m_strText;
            Token_t m_Token;
            std::size_t m_iLine = 1;
            std::size_t m_iColumn = 1;
        };

        template <class T>
        void overlayHint( std::optional<T> &Target, const std::optional<T> &Incoming )
        {
            if ( Incoming )
                Target = Incoming;
        }

        void OverlayHints( FGDClass_t &Target, const FGDClass_t &Incoming )
        {
            overlayHint( Target.Bounds, Incoming.Bounds );
            overlayHint( Target.Color, Incoming.Color );
            overlayHint( Target.Studio, Incoming.Studio );
            overlayHint( Target.Sprite, Incoming.Sprite );
            overlayHint( Target.IconSprite, Incoming.IconSprite );
            overlayHint( Target.VisualHelper, Incoming.VisualHelper );

            if ( Incoming.Sequence || Incoming.SequenceName )
            {
                Target.Sequence = Incoming.Sequence;
                Target.SequenceName = Incoming.SequenceName;
            }

            overlayHint( Target.Body, Incoming.Body );
            overlayHint( Target.Skin, Incoming.Skin );

            if ( Incoming.Studio )
                Target.StudioSource = Incoming.StudioSource;

            if ( Incoming.Sprite )
                Target.SpriteSource = Incoming.SpriteSource;

            if ( Incoming.IconSprite )
                Target.IconSource = Incoming.IconSource;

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
            std::size_t nBytes = sizeof( FGDProperty_t ) + Property.strKey.size() + Property.strType.size() + Property.strLabel.size() + Property.strDescription.size() + ( Property.DefaultValue ? Property.DefaultValue->size() : 0 );

            for ( const auto &Choice : Property.Choices )
                nBytes += sizeof( FGDChoice_t ) + Choice.strValue.size() + Choice.strLabel.size() + Choice.strDescription.size();

            for ( const auto &Flag : Property.Flags )
                nBytes += sizeof( FGDFlag_t ) + Flag.strLabel.size() + Flag.strDescription.size();

            return nBytes;
        }

        std::size_t HintBytes( const FGDClass_t &Definition )
        {
            std::size_t nBytes{};

            for ( const auto *pHint : { &Definition.Studio, &Definition.Sprite, &Definition.IconSprite, &Definition.SequenceName } )
                if ( *pHint )
                    nBytes += ( *pHint )->size();

            for ( const auto *pPath : { &Definition.StudioSource, &Definition.SpriteSource, &Definition.IconSource } )
                nBytes += pPath->native().size() * sizeof( std::filesystem::path::value_type );

            return nBytes;
        }

        class CReader
        {
        public:
            explicit CReader( const FGDReadFile &fnReadFile )
                : m_fnReadFile( fnReadFile )
            {
            }

            FGDCatalog_t Read( std::span<const std::filesystem::path> Roots )
            {
                for ( const auto &Root : Roots )
                {
                    std::set<std::filesystem::path> Seen;
                    const auto Path = Root.lexically_normal();
                    Load( Path, { Path, 1, 1 }, Seen, 0 );
                }

                m_State.resize( m_Catalog.Classes.size() );
                m_InheritanceDepth.resize( m_Catalog.Classes.size() );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Catalog.Classes.size(); ++iLoopIndex )
                    Resolve( iLoopIndex, 0 );

                return std::move( m_Catalog );
            }

        private:
            using SourceSet = std::set<std::filesystem::path>;
            using Index = std::map<std::string, std::size_t, std::less<>>;
            enum class Visit
            {
                Unvisited,
                Active,
                Done
            };

            struct ClassBinding_t
            {
                std::optional<std::size_t> Base;
                std::optional<std::size_t> Entity;
            };

            void Warn( const FGDLocation_t &Location, std::string strMessage )
            {
                if ( m_Catalog.Diagnostics.size() < MAX_WARNINGS )
                    m_Catalog.Diagnostics.push_back( { Location, std::move( strMessage ) } );
                else if ( m_Catalog.Diagnostics.size() == MAX_WARNINGS )
                    m_Catalog.Diagnostics.push_back( { Location, "Additional FGD diagnostics were omitted after the limit." } );
            }

            void Load( const std::filesystem::path &File, const FGDLocation_t &Site, SourceSet &Seen, std::size_t iDepth )
            {
                if ( File.empty() )
                    Fail( Site, "An FGD source path is empty." );

                if ( m_Active.contains( File ) )
                    Fail( Site, "FGD include cycle reaches " + File.generic_string() + '.' );

                if ( Seen.contains( File ) )
                    return;

                if ( iDepth > MAX_INCLUDE_DEPTH || ++m_nSourceCount > MAX_SOURCES )
                    Fail( Site, "FGD includes exceed the source or nesting limit." );

                std::optional<std::string> BytesValue;

                try
                {
                    if ( m_fnReadFile )
                        BytesValue = m_fnReadFile( File );
                }
                catch ( const std::exception & )
                {
                    Fail( Site, "Could not read the FGD source " + File.generic_string() + '.' );
                }

                if ( !BytesValue )
                    Fail( Site, "Could not read the FGD source " + File.generic_string() + '.' );

                if ( BytesValue->size() > MAX_SOURCE_BYTES || BytesValue->size() > MAX_CATALOG_BYTES - m_nSourceBytes )
                    Fail( Site, "The FGD source or include set exceeds the byte limit." );

                m_nSourceBytes += BytesValue->size();
                m_Active.insert( File );
                CSource SourceValue( File, *BytesValue );

                while ( !SourceValue.At( TokenKind::End ) )
                {
                    const auto Location = SourceValue.Location();
                    SourceValue.Expect( TokenKind::Directive, "Expected an FGD class or include directive." );
                    const auto strDirective = Folded( SourceValue.Word( "Expected a directive name after '@'." ) );

                    if ( strDirective == "include" )
                    {
                        auto strName = SourceValue.Quoted( "Expected a quoted FGD include path." );

                        if ( strName.empty() )
                            Fail( Location, "An FGD include path is empty." );

                        std::replace( strName.begin(), strName.end(), '\\', '/' );
                        const auto Included = ( File.parent_path() / std::filesystem::path( strName ) ).lexically_normal();
                        Load( Included, Location, Seen, iDepth + 1 );
                    }
                    else if ( strDirective == "mapsize" )
                    {
                        SourceValue.Expect( TokenKind::Open, "Expected '(' after @mapsize." );
                        SourceValue.SkipHelper( Location );
                        Warn( Location, "The FGD @mapsize directive does not set P.B.L.E. map bounds." );
                    }
                    else
                    {
                        FGDClassKind KindValue;

                        if ( strDirective == "baseclass" )
                            KindValue = FGDClassKind::Base;
                        else if ( strDirective == "pointclass" )
                            KindValue = FGDClassKind::Point;
                        else if ( strDirective == "solidclass" )
                            KindValue = FGDClassKind::Solid;
                        else
                            Fail( Location, "Unsupported FGD directive @" + strDirective + '.' );

                        AddClass( Declaration( SourceValue, KindValue, Location ) );
                    }
                }

                m_Active.erase( File );
                Seen.insert( File );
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
                    Warn( Definition.Location, "FGD class " + Definition.strName + " replaces its declaration in " +
                                                   Previous.File.generic_string() + " at line " + std::to_string( Previous.iLine ) + '.' );
                    m_Catalog.Classes[*Slot] = std::move( Definition );
                }
            }

            FGDClass_t Declaration( CSource &SourceValue, FGDClassKind KindValue, const FGDLocation_t &Location )
            {
                FGDClass_t ResultValue;
                ResultValue.KindValue = KindValue;
                ResultValue.Location = Location;

                while ( !SourceValue.Take( TokenKind::Equal ) )
                    Helper( SourceValue, ResultValue );

                ResultValue.strName = SourceValue.Word( "Expected an FGD classname after '='." );
                ResultValue.strTitle = OptionalField( SourceValue ).value_or( "" );
                ResultValue.strDescription = OptionalField( SourceValue ).value_or( "" );
                SourceValue.Expect( TokenKind::List, "Expected '[' before FGD properties." );
                std::set<std::string> Keys;

                while ( !SourceValue.Take( TokenKind::EndList ) )
                {
                    const auto Site = SourceValue.Location();
                    auto Field = Property( SourceValue );

                    if ( !Keys.insert( Folded( Field.strKey ) ).second )
                        Warn( Site, "A later FGD declaration of " + Field.strKey + " takes precedence." );

                    if ( Folded( Field.strKey ) == "origin" && Folded( Field.strType ) == "origin" )
                        ResultValue.bOriginHelper = true;

                    ResultValue.Properties.push_back( std::move( Field ) );
                }

                return ResultValue;
            }

            Vec3 SizeVector( CSource &SourceValue )
            {
                constexpr auto REQUIREMENT = "An FGD size needs three finite coordinates per vector.";

                return { SourceValue.Numeric<double>( REQUIREMENT ), SourceValue.Numeric<double>( REQUIREMENT ), SourceValue.Numeric<double>( REQUIREMENT ) };
            }

            void Helper( CSource &SourceValue, FGDClass_t &Definition )
            {
                const auto Location = SourceValue.Location();
                const auto strName = Folded( SourceValue.Word( "Expected an FGD class helper or '='." ) );
                SourceValue.Expect( TokenKind::Open, "Expected '(' after an FGD class helper." );

                if ( strName == "base" )
                {
                    do
                    {
                        if ( Definition.Bases.size() >= MAX_BASES )
                            Fail( Location, "An FGD class has too many base classes." );

                        Definition.Bases.push_back( SourceValue.Word( "Expected a base classname." ) );
                    } while ( SourceValue.Take( TokenKind::Comma ) );
                }
                else if ( strName == "size" )
                {
                    const auto vecFirst = SizeVector( SourceValue );
                    const auto Bounds = SourceValue.Take( TokenKind::Comma ) ? Bounds_t{ vecFirst, SizeVector( SourceValue ) }
                                                                             : Bounds_t{ vecFirst * -0.5, vecFirst * 0.5 };

                    if ( Bounds.vecMins.dblX >= Bounds.vecMaxs.dblX || Bounds.vecMins.dblY >= Bounds.vecMaxs.dblY || Bounds.vecMins.dblZ >= Bounds.vecMaxs.dblZ )
                        Fail( Location, "FGD size bounds must increase along each axis." );

                    Definition.Bounds = Bounds;
                }
                else if ( strName == "color" )
                {
                    std::array<std::uint8_t, 3> Color{};

                    for ( auto &iChannel : Color )
                    {
                        const auto iValue = SourceValue.Numeric<unsigned>( "FGD colors need integer channels from 0 to 255." );

                        if ( iValue > 255 )
                            Fail( Location, "FGD colors need integer channels from 0 to 255." );

                        iChannel = static_cast<std::uint8_t>( iValue );
                    }

                    Definition.Color = Color;
                }
                else if ( strName == "studio" || strName == "sprite" || strName == "iconsprite" )
                {
                    auto strPath = SourceValue.At( TokenKind::Close ) ? std::string{} : SourceValue.ReadValue();
                    auto &Target = strName == "studio" ? Definition.Studio : strName == "sprite" ? Definition.Sprite
                                                                                                 : Definition.IconSprite;
                    Target = std::move( strPath );
                    auto &Owner = strName == "studio" ? Definition.StudioSource : strName == "sprite" ? Definition.SpriteSource
                                                                                                      : Definition.IconSource;
                    Owner = Location.File;
                    Definition.VisualHelper = strName == "studio" ? FGDVisualHelper::Studio : strName == "sprite" ? FGDVisualHelper::Sprite
                                                                                                                  : FGDVisualHelper::IconSprite;
                }
                else if ( strName == "sequence" || strName == "body" || strName == "skin" )
                {
                    if ( !SourceValue.At( TokenKind::Close ) )
                    {
                        const auto strRaw = SourceValue.ReadValue();
                        auto strNumber = std::string_view( strRaw );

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

                    SourceValue.SkipHelper( Location );

                    return;
                }
                else if ( strName == "decal" )
                {
                    Definition.bDecal = true;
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

            std::optional<std::string> OptionalField( CSource &SourceValue )
            {
                if ( SourceValue.Take( TokenKind::Colon ) && SourceValue.ValueReady() )
                    return SourceValue.ReadValue();

                return {};
            }

            FGDProperty_t Property( CSource &SourceValue )
            {
                if ( ++m_nPropertyCount > MAX_PROPERTIES )
                    SourceValue.Error( "The FGD property count exceeds the limit." );

                FGDProperty_t ResultValue;
                ResultValue.strKey = SourceValue.Word( "Expected an FGD property key or ']'." );
                SourceValue.Expect( TokenKind::Open, "Expected '(' before the FGD property type." );
                ResultValue.strType = SourceValue.Word( "Expected an FGD property type." );
                SourceValue.Expect( TokenKind::Close, "Expected ')' after the FGD property type." );
                ResultValue.strLabel = OptionalField( SourceValue ).value_or( "" );
                ResultValue.DefaultValue = OptionalField( SourceValue );
                ResultValue.strDescription = OptionalField( SourceValue ).value_or( "" );

                if ( SourceValue.Take( TokenKind::Equal ) )
                    Options( SourceValue, ResultValue );

                return ResultValue;
            }

            void Options( CSource &SourceValue, FGDProperty_t &Property )
            {
                const bool bFlags = Equivalent( Property.strType, "flags" );

                if ( !bFlags && !Equivalent( Property.strType, "choices" ) )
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
                        const auto Bit = Number<std::uint32_t>( strValue );

                        if ( !Bit || !std::has_single_bit( *Bit ) )
                            Fail( Location, "An FGD flag must use a single unsigned 32-bit mask bit." );

                        const auto Selected = OptionalField( SourceValue );
                        const auto Checked = Selected ? Number<unsigned>( *Selected ) : std::optional<unsigned>{ 0 };

                        if ( !Checked || *Checked > 1 )
                            Fail( Location, "An FGD flag default must be 0 or 1." );

                        OverlayFlag( Property.Flags, { *Bit, std::move( strLabel ), *Checked == 1, OptionalField( SourceValue ).value_or( "" ) } );
                    }
                    else
                    {
                        auto strDescription = OptionalField( SourceValue ).value_or( "" );
                        const auto [Slot, bInserted] = Choices.try_emplace( strValue, Property.Choices.size() );
                        FGDChoice_t Choice{ std::move( strValue ), std::move( strLabel ), std::move( strDescription ) };

                        if ( bInserted )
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
                                  const FGDProperty_t &Incoming, const FGDLocation_t &Location )
            {
                ChargeInheritance( EstimatedBytes( Incoming ), Location );
                const auto [Slot, bInserted] = Indexes.try_emplace( Folded( Incoming.strKey ), Properties.size() );

                if ( bInserted )
                {
                    Properties.push_back( Incoming );

                    return;
                }

                auto &Current = Properties[Slot->second];

                if ( Equivalent( Current.strType, "flags" ) && Equivalent( Incoming.strType, "flags" ) )
                {
                    auto Merged = std::move( Current.Flags );

                    for ( const auto &Flag : Incoming.Flags )
                        OverlayFlag( Merged, Flag );

                    Current = Incoming;
                    Current.Flags = std::move( Merged );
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
                    const auto Found = m_Bindings.find( Folded( strBase ) );

                    if ( Found == m_Bindings.end() )
                        Fail( Definition.Location, "FGD class " + Definition.strName + " has an unknown base named " + strBase + '.' );

                    const auto &BindingValue = Found->second;
                    const auto iParent = BindingValue.Base ? *BindingValue.Base : *BindingValue.Entity;
                    Resolve( iParent, iDepth + 1 );

                    if ( m_InheritanceDepth[iParent] == MAX_INHERITANCE_DEPTH )
                        Fail( Definition.Location, "FGD inheritance exceeds the nesting limit." );

                    m_InheritanceDepth[iIndex] = std::max( m_InheritanceDepth[iIndex], m_InheritanceDepth[iParent] + 1 );
                    const auto &Resolved = m_Catalog.Classes[iParent];
                    ChargeInheritance( HintBytes( Resolved ), Definition.Location );
                    OverlayHints( Effective, Resolved );

                    for ( const auto &Property : Resolved.Properties )
                        OverlayProperty( Effective.Properties, PropertyIndex, Property, Definition.Location );
                }

                ChargeInheritance( HintBytes( Definition ), Definition.Location );
                OverlayHints( Effective, Definition );

                for ( const auto &Property : Definition.Properties )
                    OverlayProperty( Effective.Properties, PropertyIndex, Property, Definition.Location );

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
                Definition.bDecal = Effective.bDecal;
                Definition.bOriginHelper = Effective.bOriginHelper;
                Definition.Properties = std::move( Effective.Properties );
                m_State[iIndex] = Visit::Done;
            }

            const FGDReadFile &m_fnReadFile;
            FGDCatalog_t m_Catalog;
            SourceSet m_Active;
            std::map<std::string, ClassBinding_t> m_Bindings;
            std::vector<Visit> m_State;
            std::vector<std::size_t> m_InheritanceDepth;
            std::size_t m_nSourceCount{};
            std::size_t m_nSourceBytes{};
            std::size_t m_nDeclarationCount{};
            std::size_t m_nPropertyCount{};
            std::size_t m_nOptionCount{};
            std::size_t m_nResolvedBytes{};
        };
    }

    const FGDClass_t *FGDCatalog_t::Find( std::string_view strName ) const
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

    FGDReadResult ReadFGDCatalog( std::span<const std::filesystem::path> Roots, const FGDReadFile &fnReadFile )
    {
        try
        {
            return CReader( fnReadFile ).Read( Roots );
        }
        catch ( FGDFailure_t &Rejected )
        {
            return std::move( Rejected.Diagnostic );
        }
    }
}
