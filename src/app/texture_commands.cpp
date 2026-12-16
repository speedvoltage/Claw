#include "main_window.h"

#include "map_views.h"
#include "map_window.h"
#include "texture_library.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPixmap>
#include <QSignalBlocker>
#include <QStatusBar>

#include <algorithm>

namespace pble
{
    namespace
    {
        QString TextureMountKey( const QString &strPath )
        {
            const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

            return "Files/textureMounts/" + QString::fromLatin1( Digest );
        }

        QString InitialTexture( const OpenMap_t &Map )
        {
            const auto &Textures = Map.TextureCatalog.Textures();

            if ( Textures.isEmpty() )
                return {};

            for ( const auto &[ID, Brush] : Map.Document.Brushes() )
            {
                for ( const auto &Face : Brush.Faces() )
                {
                    if ( const auto *pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) ) )
                        return pTexture->strName;
                }
            }

            static const QStringList Tools{ "aaatrigger", "bevel", "bevelbrush", "clip", "hint", "null", "origin", "skip", "sky", "trigger" };

            for ( auto It = Textures.cbegin(); It != Textures.cend(); ++It )
                if ( It.key().front().isLetterOrNumber() && !Tools.contains( It.key() ) )
                    return It->strName;

            return Textures.first().strName;
        }
    }

    void CMainWindow::InitializeTextureCommands( QMenu *pMenu, QMenu *pAdditional )
    {
        MapAction( pAdditional, "Texture Library...", {}, [this]( CMapWindow &Window )
                   {
                       const auto Target = Window.Map()->Tool == ViewTool::Face ? TextureBrowseTarget::Faces : TextureBrowseTarget::Solids;
                       BrowseMapTextures( Window, Target );
                   } );

        m_pReplaceTexturesAction = MapAction( pMenu, "Replace Textures...", {}, [this]( CMapWindow &Window )
                                              {
                                                  const auto pMap = Window.Map();
                                                  ReplaceTextures( Window, pMap->Tool == ViewTool::Face ? pMap->FaceMaterial() : pMap->strCurrentTexture );
                                              } );

        MapAction( pAdditional, "Face Properties", {}, [this]( CMapWindow &Window )
                   {
                       SetMapTool( Window, ViewTool::Face );
                   } );
    }

    void CMainWindow::RememberTexture( OpenMap_t &Map, const QString &strName )
    {
        const auto *pTexture = Map.TextureCatalog.Find( strName );
        const QString strMaterial = pTexture ? pTexture->strName : strName;

        if ( strMaterial.isEmpty() )
            return;

        Map.RecentTextures.removeAll( strMaterial );
        Map.RecentTextures.prepend( strMaterial );

        if ( Map.RecentTextures.size() > 12 )
            Map.RecentTextures.removeLast();

        const int iRow = m_pTextures->findText( strMaterial, Qt::MatchFixedString );

        if ( iRow != 0 && ( iRow > 0 || Map.strTextureGroup.isEmpty() ) && CurrentMapWindow() && CurrentMapWindow()->Map().get() == &Map )
        {
            const QSignalBlocker Quiet( m_pTextures );
            const auto strCurrent = m_pTextures->currentText();

            if ( iRow > 0 )
                m_pTextures->removeItem( iRow );

            m_pTextures->insertItem( 0, strMaterial );
            m_pTextures->setCurrentIndex( m_pTextures->findText( strCurrent, Qt::MatchFixedString ) );
            m_pTextures->setEditText( strCurrent );
        }
    }

    void CMainWindow::SetCurrentTexture( OpenMap_t &Map, const QString &strName, bool bExplicitChoice )
    {
        Map.strCurrentTexture = strName;

        if ( Map.FaceTextureOverride ||
             ( bExplicitChoice && ( Map.Tool == ViewTool::Face || Map.LiftedFace ||
                                    !Map.SelectedFaces.empty() || !Map.Editing.GetSelection().empty() ) ) )
            Map.FaceTextureOverride = strName;

        Map.Editing.SetCurrentTexture( strName.toStdString() );
        const auto *pActive = CurrentMapWindow();

        if ( pActive && pActive->Map().get() == &Map )
        {
            if ( m_pTextures->currentText() != strName )
            {
                const QSignalBlocker Quiet( m_pTextures );
                m_pTextures->setEditText( strName );
            }

            UpdateTexturePreview( &Map );
            UpdateActions();
        }
    }

    void CMainWindow::UpdateTexturePreview( const OpenMap_t *pMap )
    {
        const auto *pTexture = pMap ? pMap->TextureCatalog.Find( pMap->strCurrentTexture ) : nullptr;
        m_pTexturePreview->setWordWrap( !pTexture );
        m_pTextureDimensions->setText( pTexture ? tr( "%1x%2" ).arg( pTexture->Image.width() ).arg( pTexture->Image.height() ) : QString{} );

        if ( pTexture )
        {
            const auto Scaled = pTexture->Image.scaled( m_pTexturePreview->contentsRect().size(), Qt::KeepAspectRatio );
            m_pTexturePreview->setPixmap( QPixmap::fromImage( Scaled ) );
            m_pTexturePreview->setToolTip( QString( "%1 × %2" ).arg( pTexture->Image.width() ).arg( pTexture->Image.height() ) );
        }
        else
        {
            if ( pMap )
                m_pTexturePreview->setText( pMap->TextureCatalog.Textures().isEmpty() ? tr( "Add a WAD in the Texture Library." )
                                                                                      : tr( "Choose a loaded texture to preview it." ) );
            else
                m_pTexturePreview->clear();

            m_pTexturePreview->setToolTip( {} );
        }

        UpdateFaceTexturePreview( pMap );
    }

    void CMainWindow::UpdateFaceTexturePreview( const OpenMap_t *pMap )
    {
        if ( !m_pFaceInspector )
            return;

        const auto strName = pMap ? pMap->FaceMaterial() : QString{};
        const auto *pTexture = pMap ? pMap->TextureCatalog.Find( strName ) : nullptr;
        m_pFaceInspector->SetCurrentTexture( strName, pTexture ? pTexture->Image : QImage{}, m_pTextureGroups->currentIndex() );
    }

    void CMainWindow::UpdateMaterialImages( OpenMap_t &Map, bool bCurrentWasLoaded )
    {
        if ( Map.strCurrentTexture.isEmpty() || ( bCurrentWasLoaded && !Map.TextureCatalog.Find( Map.strCurrentTexture ) ) )
            SetCurrentTexture( Map, InitialTexture( Map ) );

        for ( auto pWindow : Windows( &Map ) )
            pWindow->Views()->SetMaterialImages( Map.TextureCatalog.GetImages() );

        if ( !Map.DecalOrigins.empty() )
            UpdatePointEntities( Map );

        if ( ActiveDocument() == &Map.Document )
            UpdatePanels();
    }

    QStringList CMainWindow::LoadReferencedWads( OpenMap_t &Map, const std::optional<QString> &SourceOverride, QStringList *pMissing )
    {
        const auto strKey = TextureMountKey( Map.strFilePath );
        QStringList Problems;

        if ( !SourceOverride && m_Settings.contains( strKey ) )
            Map.TextureMounts = m_Settings.value( strKey ).toStringList();

        if ( Map.TextureMounts )
        {
            for ( const auto &strPath : *Map.TextureMounts )
            {
                const auto strError = Map.TextureCatalog.AddWAD( strPath );

                if ( !strError.isEmpty() )
                    Problems.push_back( QString( "%1 - %2" ).arg( QFileInfo( strPath ).fileName(), strError ) );
            }

            return Problems;
        }

        const auto &Properties = Map.Document.Metadata().WorldProperties;
        const auto Entry = std::find_if( Properties.rbegin(), Properties.rend(), []( const auto &Property )
                                         {
                                             return QString::fromStdString( Property.first ).compare( "wad", Qt::CaseInsensitive ) == 0;
                                         } );

        if ( Entry == Properties.rend() )
            return {};

        const auto Root = QFileInfo( SourceOverride.value_or( Map.strFilePath ) ).dir();
        const auto References = QString::fromStdString( Entry->second ).split( ';', Qt::SkipEmptyParts );

        for ( auto strReference : References )
        {
            strReference = QDir::cleanPath( strReference.trimmed().replace( '\\', '/' ) );
            const QFileInfo Info( strReference );

            if ( Info.suffix().compare( "wad", Qt::CaseInsensitive ) != 0 )
                continue;

            const bool bRelative = QDir::isRelativePath( strReference ) && !strReference.startsWith( "../" ) && !strReference.contains( ':' );
            const auto strBesideMap = Root.filePath( Info.fileName() );
            const auto strSubdirectory = bRelative ? Root.filePath( strReference ) : QString();
            const auto &strLocalPath = QFileInfo( strSubdirectory ).isFile() ? strSubdirectory : strBesideMap;

            if ( pMissing && !QFileInfo::exists( strLocalPath ) )
            {
                pMissing->append( Info.fileName() );
                continue;
            }

            const auto strError = Map.TextureCatalog.AddWAD( strLocalPath );

            if ( !strError.isEmpty() )
                Problems.push_back( QString( "%1 - %2" ).arg( Info.fileName(), strError ) );
        }

        return Problems;
    }

    void CMainWindow::RememberTextureMounts( const QString &strPath, const OpenMap_t &Map )
    {
        if ( strPath.isEmpty() )
            return;

        const auto strKey = TextureMountKey( strPath );

        if ( Map.TextureMounts )
        {
            m_Settings.setValue( strKey, *Map.TextureMounts );
        }
        else if ( const auto &Paths = Map.TextureCatalog.LocalArchivePaths(); !Paths.isEmpty() )
        {
            m_Settings.setValue( strKey, Paths );
        }
        else
        {
            m_Settings.remove( strKey );
        }
    }

    void CMainWindow::BrowseMapTextures( CMapWindow &Window, TextureBrowseTarget Target )
    {
        const auto pMap = Window.Map();
        QStringList Used;

        for ( const auto &Entry : pMap->Document.Brushes() )
            for ( const auto &Face : Entry.second.Faces() )
                if ( !Face.Texture.strName.empty() )
                    Used.push_back( QString::fromStdString( Face.Texture.strName ) );

        const auto MountedBefore = pMap->TextureCatalog.LocalArchivePaths();
        const bool bCurrentWasLoaded = pMap->TextureCatalog.Find( pMap->strCurrentTexture ) != nullptr;
        const auto strCurrent = Target == TextureBrowseTarget::Faces ? pMap->FaceMaterial() : pMap->strCurrentTexture;
        auto pParent = Target == TextureBrowseTarget::Faces && m_pFaceSheet->isVisible() ? static_cast<QWidget *>( m_pFaceSheet ) : this;
        const auto Choice = BrowseTextures( *pParent, m_Settings, pMap->TextureCatalog, strCurrent, Used, pMap->RecentTextures, pMap->strTextureGroup );

        if ( Choice )
            pMap->strTextureGroup = Choice->strGroup;

        if ( const auto &MountedAfter = pMap->TextureCatalog.LocalArchivePaths(); MountedAfter != MountedBefore )
        {
            pMap->TextureMounts = MountedAfter;
            pMap->LastAutosave.reset();
            RememberTextureMounts( pMap->strFilePath, *pMap );

            if ( const auto *pProfile = m_GameProfiles.Find( pMap->strProfileID ) )
                UpdateMapLighting( *pMap, *pProfile );
        }

        UpdateMaterialImages( *pMap, bCurrentWasLoaded );

        if ( !Choice )
            return;

        if ( Choice->ActionValue == TextureLibraryAction::Replace )
        {
            ReplaceTextures( Window, Choice->strMaterial );

            return;
        }

        RememberTexture( *pMap, Choice->strMaterial );
        SetCurrentTexture( *pMap, Choice->strMaterial, true );

        if ( Choice->ActionValue != TextureLibraryAction::Mark )
            return;

        const auto fnMatches = [&]( const BrushFace_t &Face )
        {
            return QString::fromStdString( Face.Texture.strName ).compare( Choice->strMaterial, Qt::CaseInsensitive ) == 0;
        };

        if ( Target == TextureBrowseTarget::Faces )
        {
            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
            {
                if ( pMap->Hidden.contains( ID ) )
                    continue;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
                    if ( fnMatches( Brush.Faces()[iLoopIndex] ) )
                        pMap->SelectFace( { ID, iLoopIndex } );
            }

            pMap->bNeedsFaceSeed = false;
            UpdateFaceViews( *pMap );
        }
        else
        {
            auto SelectionValue = pMap->Editing.GetSelection();

            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
                if ( !pMap->Hidden.contains( ID ) && std::ranges::any_of( Brush.Faces(), fnMatches ) )
                    SelectionValue.insert( ID );

            SetMapSelection( *pMap, std::move( SelectionValue ), pMap->PointSelection, true );
        }
    }

    void CMainWindow::ReplaceTextures( CMapWindow &Window, const QString &strInitialMatch )
    {
        const auto pMap = Window.Map();
        QDialog Dialog( pMap->Tool == ViewTool::Face && m_pFaceSheet->isVisible() ? static_cast<QWidget *>( m_pFaceSheet ) : this );
        Dialog.setWindowTitle( "Replace Textures" );
        QFormLayout Form( &Dialog );
        auto pMatch = new QLineEdit( strInitialMatch, &Dialog );
        pMatch->setObjectName( "TextureMatch" );

        auto pReplacement = new QLineEdit( &Dialog );
        pReplacement->setObjectName( "TextureReplacement" );

        auto pApproach = new QComboBox( &Dialog );
        pApproach->setObjectName( "TextureReplaceMode" );
        pApproach->addItems( { "Exact Name", "Replace Full Name if It Contains Match", "Replace Matching Part of Name" } );

        auto pSelectedOnly = new QCheckBox( "Selected Faces or Solids Only", &Dialog );
        pSelectedOnly->setObjectName( "TextureReplaceSelectedOnly" );

        auto pIncludeHidden = new QCheckBox( "Include Hidden Solids", &Dialog );
        pIncludeHidden->setObjectName( "TextureReplaceHidden" );

        auto pMarkOnly = new QCheckBox( "Mark Matches Without Changing Materials", &Dialog );
        pMarkOnly->setObjectName( "TextureReplaceMarkOnly" );
        connect( pMarkOnly, &QCheckBox::toggled, pReplacement, &QWidget::setDisabled );
        Form.addRow( "Find", pMatch );
        Form.addRow( "Replace With", pReplacement );
        Form.addRow( "Match", pApproach );
        Form.addRow( pSelectedOnly );
        Form.addRow( pIncludeHidden );
        Form.addRow( pMarkOnly );

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
        connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
        connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        Form.addRow( pButtons );
        ApplyDialogStyle( Dialog );

        if ( Dialog.exec() != QDialog::Accepted )
            return;

        if ( pMatch->text().isEmpty() || ( !pMarkOnly->isChecked() && pReplacement->text().isEmpty() ) )
        {
            statusBar()->showMessage( "Enter a texture name and a replacement, or choose Mark Matches.", 5000 );

            return;
        }

        std::vector<FaceID_t> Marked;
        std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;
        const bool bFaceMode = pMap->Tool == ViewTool::Face;

        for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
        {
            if ( !pIncludeHidden->isChecked() && pMap->Hidden.contains( ID ) )
                continue;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
            {
                const FaceID_t Face{ ID, iLoopIndex };

                if ( pSelectedOnly->isChecked() && !( bFaceMode ? pMap->SelectedFaces.contains( Face )
                                                                : pMap->Editing.GetSelection().contains( ID ) ) )
                    continue;

                auto Texture = Brush.Faces()[iLoopIndex].Texture;
                auto strName = QString::fromStdString( Texture.strName );
                const bool bExact = pApproach->currentIndex() == 0;

                if ( bExact ? strName.compare( pMatch->text(), Qt::CaseInsensitive ) != 0
                            : !strName.contains( pMatch->text(), Qt::CaseInsensitive ) )
                    continue;

                if ( pMarkOnly->isChecked() )
                {
                    Marked.push_back( Face );

                    continue;
                }

                if ( pApproach->currentIndex() == 2 )
                    strName.replace( pMatch->text(), pReplacement->text(), Qt::CaseInsensitive );
                else
                    strName = pReplacement->text();

                Texture.strName = strName.toStdString();
                Changes.emplace_back( Face, std::move( Texture ) );
            }
        }

        if ( pMarkOnly->isChecked() )
        {
            pMap->ResetFaceSelection();

            for ( const auto ID : Marked )
                pMap->SelectFace( ID );

            if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map() == pMap )
                SetMapTool( *pActive, ViewTool::Face, false );
            else
                UpdateFaceViews( *pMap );
        }
        else
        {
            CommitFaceTextures( *pMap, Changes );
        }
    }
}
