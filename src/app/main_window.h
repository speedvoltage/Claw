#pragma once

#include "editor_options.h"
#include "game_profiles.h"
#include "io/prefab.h"
#include "terrain_brush.h"

#include <QMainWindow>
#include <QImage>
#include <QPointer>
#include "editor_settings.h"
#include <QTimer>

#include <array>
#include <functional>
#include <memory>
#include <set>

class QCloseEvent;
class QCheckBox;
class QComboBox;
class QDialog;
class QDockWidget;
class QFormLayout;
class QLabel;
class QListWidget;
class QMenu;
class QMdiArea;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTabBar;
class QTreeWidget;
class QToolBar;
class QVBoxLayout;

namespace claw
{

class FaceInspector;
class CBuildOutputDialog;
class CEntityPicker;
class CEntityReport;
struct EntityReportAction_t;
class MapViews;
class CMapWindow;
struct DecalView_t;
class CSidebarLayout;
class CPrimitivePanel;
struct OpenMap_t;
struct BrushEntityOptions_t;
struct FaceHit;
struct FaceID_t;
struct TextureFace_t;
enum class FaceAdjustment;

class CMainWindow final : public QMainWindow
{
public:
    void CycleMap( int iStep );
    void LogMessage( const QString &strText, QtMsgType Severity = QtInfoMsg, ObjectID_t Brush = {} );

    CMainWindow();
    ~CMainWindow() override;

    void OpenMapFile( const QString &strPath );
    CDocument *ActiveDocument() const;
    MapViews *ActiveViews() const;
    void RefreshDocument( CDocument &Document, const EditResult &Edit );

protected:
    void dragEnterEvent( QDragEnterEvent *pEvent ) override;
    void dropEvent( QDropEvent *pEvent ) override;
    void showEvent( QShowEvent *pEvent ) override;
    void closeEvent( QCloseEvent *pEvent ) override;
    bool eventFilter( QObject *pObject, QEvent *pEvent ) override;

private:
    friend class CMapWindow;
    friend void ObserveEditor( CMainWindow &Window );
    CMapWindow *CurrentMapWindow() const;
    QList<CMapWindow *> Windows( const OpenMap_t *pMap = nullptr ) const;
    CMapWindow *AddMapWindow( const std::shared_ptr<OpenMap_t> &pMap,
                              std::optional<Projection> Independent );
    bool ShowMap( const std::shared_ptr<OpenMap_t> &pMap );
    void NewMap();
    bool PrepareNewRoom( CDocument &Document, MapCamera_t &Camera );
    void NewView();
    Projection NextIndependentProjection();
    bool CanClose( CMapWindow &Window );
    bool ConfirmMapClose( std::shared_ptr<OpenMap_t> pMap );
    void InitializeMenus();
    void FindAction( QAction *pFind );
    void InitializeFileCommands( QMenu *pMenu );
    void InitializeCompileCommands( QMenu *pMenu );
    CBuildOutputDialog *m_pCompileOutput{};
    QAction *m_pRunMapAction{};
    QAction *m_pCancelBuild{};
    QAction *m_pCopyBuildLog{};
    QAction *m_pLoadBuildPointfile{};
    void InitializeRecoveryCommands( QMenu *pMenu );
    void ConfigureAutosave();
    void AutosaveDocuments( bool bManual = false, const OpenMap_t *pOnlyMap = nullptr );
    void OpenRecoveryDrafts( bool bStartup );
    void FinishRecovery( OpenMap_t &Map, bool bRetainHistory = false );
    void RunMap( CMapWindow &Window );
    void CenterOpenedMap( OpenMap_t &Map );
    void InitializeBackgroundCommands( QMenu *pMenu );
    void AddBackgroundMenu( QMenu *pMenu, QAction *pBefore );
    void EditBackground( CMapWindow &Window, int iCommand );
    void RememberBackgrounds( const OpenMap_t &Map, const QString &strKey );
    void RestoreBackgrounds( OpenMap_t &Map, const QString &strKey );
    QList<QAction *> m_BackgroundActions;
    void RememberCamera( const OpenMap_t &Map );
    void RestoreCamera( OpenMap_t &Map );
    static QString WithExtension( QWidget &Parent, QString strPath, const char *pszExtension );

    enum class SaveMode
    {
        Save,
        SaveAs,
        Recovery,
        Incremental
    };

    bool SaveMapFile( std::shared_ptr<OpenMap_t> pMap, SaveMode Mode );
    bool WriteCheckpoint( const QString &strBasePath, const MapWriteResult &Result );
    void ExportMapFile( std::shared_ptr<OpenMap_t> pMap, bool bRepeat );
    void ExportJMFFile( std::shared_ptr<OpenMap_t> pMap );
    bool CanExportGeometry( const std::shared_ptr<OpenMap_t> &pMap );
    void ExportObjFile( std::shared_ptr<OpenMap_t> pMap, const QString &strSuggestion );
    void ExportDxfFile( std::shared_ptr<OpenMap_t> pMap );
    bool CanWriteMapPath( const QString &strPath, const OpenMap_t *pReplacing );
    void RememberOpenedMap( const QString &strPath );
    void AddRecentMap( const QString &strPath );
    void UpdateRecentMaps();
    static void SetToolbarIcon( QAction *pAction, const char *pszName );
    void InitializeBars();
    void SeparateDockTools();
    void InitializeEditCommands( QMenu *pMenu );
    void SnapIndividually( CMapWindow &Window );
    void InitializeTransformCommands( QMenu *pMenu );
    void InitializeGeometryCommands( QMenu *pMenu, QMenu *pAdditional );
    void InitializePrimitiveControls( QFormLayout *pForm );
    void UpdatePrimitiveControls( OpenMap_t *pMap );
    void HollowSelectedBrushes( CMapWindow &Window );
    void ScaleSelectedVertices( CMapWindow &Window );
    void InitializeTextureCommands( QMenu *pMenu, QMenu *pAdditional );
    void InitializeGameCommands( QMenu *pMenu );
    void ConnectEntities( CMapWindow &Window );
    void UpdateModelActions( const OpenMap_t &Map );
    void UseSelectedModel( OpenMap_t &Map, bool bReload );
    void InitializeEntityCommands( QMenu *pEditMenu, QMenu *pToolsMenu );
    void InitializeOrganizationCommands( QMenu *pEditMenu, QMenu *pViewMenu, QMenu *pAdditional );
    void InitializeAnnotationCommands( QMenu *pMapMenu, QMenu *pViewMenu, QMenu *pAdditional );
    void InitializePrefabCommands( QMenu *pMenu, QMenu *pAdditional );
    void ShowSelectionContext( CMapWindow &Window, QPoint Position );
    void InitializeDiagnosticCommands( QMenu *pMapMenu );
    void RunEntityReport();
    void UpdateEntityReport( bool bForce = false );
    void RunReportAction( const EntityReportAction_t &Action );
    void RunMapDiagnostics( CMapWindow &Window );
    void FindCompilerBrush( CMapWindow &Window );
    void EditPrefabLibrary();
    bool SavePrefabLibrary( QWidget &Parent, bool bSaveAs = false );
    bool ConfirmPrefabClose( QWidget &Parent );
    bool StorePrefabEntry( QWidget &Parent, PrefabEntry_t Draft, PrefabEntry_t *pPrior );
    void CreatePrefab( CMapWindow &Window );
    void PlacePrefab( CMapWindow &Window, bool bFitDraft, const QString &strSelectedName = {} );
    void SetMapSelection( OpenMap_t &Map, std::set<ObjectID_t> Brushes, std::set<EntityId> Points, bool bIncludeHidden = false );
    void GoToBrush( ObjectID_t ID );
    void CenterMapSelection( CMapWindow &Window );
    void CenterCameraSelection( const OpenMap_t &Map );
    void SyncOrdinarySelection( OpenMap_t &Map, bool bForce = false );
    void SelectPointInMap( OpenMap_t &Map, EntityId ID, bool bAdditive );
    void ApplyOrdinaryGrouping( CMapWindow &Window, bool bUngroup );
    void HideMapMembers( CMapWindow &Window, bool bUnselected );
    void MoveToVISGroup( CMapWindow &Window );
    void QuickHide( CMapWindow &Window, bool bUnselected );
    void SetSelectionLevel( OpenMap_t &Map, int iLevel );
    void InitializeAutoFilters();
    void RememberAutoExpansion( const OpenMap_t &Map );
    void RestoreAutoExpansion( OpenMap_t &Map );
    void UpdateAutoFilterChecks( OpenMap_t *pMap, const EditResult *pEdit = nullptr );
    void AddSessionHidden( const OpenMap_t &Map, std::set<ObjectID_t> &Brushes, std::set<EntityId> &Points ) const;
    void MarkVisibilityGroup( CMapWindow &Window );
    void UpdateOrganizationActions( const OpenMap_t &Map );
    void UpdateAnnotationActions( const OpenMap_t &Map );
    void UpdateAnnotationViews( OpenMap_t &Map );
    void InitializeCompilerOverlays( QMenu *pMenu );
    QString CompilerFilesDirectory( const OpenMap_t &Map ) const;
    void LoadCompilerOverlay( OpenMap_t &Map, const QString &strPath, bool bManual );
    void EditCompilerOverlay( OpenMap_t &Map, bool bPortals );
    void OpenPointfile( CMapWindow &Window );
    QString LoadPointfile( OpenMap_t &Map, const QString &strFilename, bool bFromCompile = false );
    void CenterLeakPoint( OpenMap_t &Map );
    void BeginAnnotationDrag( CMapWindow &Window, Projection ProjectionValue, Vec3 vecPoint, Vec3 vecSnapped, double dblRadius,
                              Qt::KeyboardModifiers Modifiers );
    void MoveAnnotationDrag( CMapWindow &Window, Vec3 vecPoint, bool bSnap );
    void EndAnnotationDrag( CMapWindow &Window, Vec3 vecPoint, bool bMoved, bool bSnap );
    void CancelAnnotationDrag( OpenMap_t &Map );
    void EditMapPath( CMapWindow &Window );
    void EditMapPathNode( CMapWindow &Window );
    void ShowPathContext( CMapWindow &Window, Projection ProjectionValue, Vec3 vecPoint, double dblRadius, QPoint Position );
    void ShowActiveMapCamera( OpenMap_t &Map, bool bForce = true );
    void AnnotationKey( CMapWindow &Window, int iKey );
    void PlaceDecal( CMapWindow &Window, FaceHit HitValue );
    void FlipSelectedDecal( OpenMap_t &Map );
    void PreviewDecal( CMapWindow &Window, std::optional<FaceHit> HitValue );
    void UpdateMapTabs();
    void UpdateWindowCaption();
    void UpdateSkybox( OpenMap_t &Map );
    void UpdateMapLighting( OpenMap_t &Map, const GameProfile_t &Profile );
    void ReloadChangedWads( OpenMap_t &Map, QTimer *pReload );
    const GameProfile_t *ProfileForMap( const QString &strPath );
    void ActivateMapProfile( OpenMap_t &Map, const GameProfile_t &Profile );
    void RememberMapProfile( const OpenMap_t &Map, const QString &strDestination = {} );
    void ChooseMapProfile( CMapWindow &Window );
    void EditProfiles();
    void ApplyProfiles( const QString &strSelectedID, bool bReload );
    void UpdateObjectTypes( OpenMap_t *pMap );
    void UpdatePointEntities( OpenMap_t &Map );
    void UpdateBrushEntityColors( OpenMap_t &Map );
    void MoveEntityDraft( OpenMap_t &Map, Vec3 vecPoint, Projection ProjectionValue );
    void PlacePointOnFace( CMapWindow &Window, FaceHit HitValue );
    void ConfirmEntityDraft( OpenMap_t &Map );
    void CancelEntityDraft( OpenMap_t &Map );
    void BeginPointMove( OpenMap_t &Map, EntityId ID, Projection ProjectionValue, Vec3 vecPoint );
    QWidget &InspectorOwner( bool bActivate );
    void FollowObjectSelection();
    void EditObjectProperties( CMapWindow &Window, bool bActivate = true );
    void EditObjectVISGroup( CMapWindow &Window, bool bActivate = true );
    void EditEntityByID( CMapWindow &Window, EntityId ID );
    void EditMapProperties( CMapWindow &Window );
    void ShowEntityProperties( std::shared_ptr<OpenMap_t> pMap, const std::set<EntityId> &Entities,
                               const BrushEntityOptions_t *pBrush = nullptr,
                               std::optional<std::size_t> PropertyRow = {}, bool bActivate = true );
    void TieSelectedBrushes( CMapWindow &Window );
    void ReturnSelectedBrushesToWorld( CMapWindow &Window );
    void InitializeFaceInspector();
    void UpdateFaceSheetVisibility( const OpenMap_t *pMap );
    void PlaceFaceSheet();
    ObjectID_t MessageBrush( QPoint Position ) const;
    void UpdateMessages();
    void SetMapTool( CMapWindow &Window, ViewTool Tool, bool bSeedFaceSelection = true );
    enum class TextureBrowseTarget
    {
        Solids,
        Faces
    };
    void BrowseMapTextures( CMapWindow &Window, TextureBrowseTarget Target );
    void ReplaceTextures( CMapWindow &Window, const QString &strInitialMatch );
    void RememberTexture( OpenMap_t &Map, const QString &strName );
    void SetCurrentTexture( OpenMap_t &Map, const QString &strName, bool bExplicitChoice = false );
    void UpdateTexturePreview( const OpenMap_t *pMap );
    void UpdateMaterialImages( OpenMap_t &Map, bool bCurrentWasLoaded );
    QStringList LoadReferencedWads( OpenMap_t &Map, const std::optional<QString> &SourceOverride = {}, QStringList *pMissing = nullptr );
    void RememberTextureMounts( const QString &strPath, const OpenMap_t &Map );
    void UpdateFaceViews( OpenMap_t &Map );
    void UpdateFaceInspector( const OpenMap_t *pMap, bool bResetValues = true );
    void UpdateFaceTexturePreview( const OpenMap_t *pMap );
    void ClearFaceSelection( OpenMap_t &Map );
    void HandleFaceClick( CMapWindow &Window, FaceHit HitValue, QVector3D vecRight, QVector3D vecUp,
                          Qt::MouseButton Button, Qt::KeyboardModifiers Modifiers );
    void FitTextureDialog( OpenMap_t &Map, const std::vector<TextureFace_t> &Faces );
    void AdjustFaces( OpenMap_t &Map, FaceAdjustment Adjustment );
    std::optional<DocumentVersion_t> CommitFaceTextures( OpenMap_t &Map,
                                                         const std::vector<std::pair<FaceID_t, TextureProjection_t>> &Updates, std::optional<DocumentVersion_t> Previous = {} );
    bool CopySelection( CMapWindow &Window );
    void DeleteSelection( CMapWindow &Window );
    void PasteSelection( CMapWindow &Window, bool bSpecial );
    void NumericTransform( CMapWindow &Window );
    void AlignSelection( CMapWindow &Window, bool bHorizontal, bool bMaximum );
    void ApplyCurrentTexture( CMapWindow &Window );
    void SetPreferences();
    QAction *MapAction( QMenu *pMenu, const QString &strText, const QKeySequence &Shortcut,
                        std::function<void( CMapWindow & )> fnCommand );
    void UpdateWindowList();
    void UpdateActions();
    void UpdateStatus();
    void UpdatePanels();
    void UpdateNullIcon( const OpenMap_t *pMap );
    void SetVisibility( OpenMap_t &Map );
    void SaveMapLayout();
    bool LoadMapLayout( const std::shared_ptr<OpenMap_t> &pMap );
    void ArrangeIcons();
    void ShowHelp();
    void ShowOptions();

    CEditorSettings &m_Settings;
    QTimer m_AutosaveTimer;
    QString m_strActiveAutosaveDirectory;
    int m_nActiveAutosaveIterations{};
    int m_nActiveAutosaveMegabytes{};
    EditorOptions_t m_Options;
    GameProfiles_t m_GameProfiles;
    PrefabLibrary_t m_Prefabs;
    QString m_strPrefabPath;
    bool m_bPrefabDirty{};
    QMdiArea *m_pArea{};
    QTabBar *m_pMapTabs{};
    OpenMap_t *m_pClosingTab{};
    QMenu *m_pElements{};
    QMenu *m_pWindowMenu{};
    QMenu *m_pRecentMaps{};
    QList<QAction *> m_WindowList;
    QList<QAction *> m_MapActions;
    QList<QAction *> m_SelectionActions;
    QList<QAction *> m_PlanarActions;
    QList<QAction *> m_AlignmentActions;
    QPointer<CMapWindow> m_pLastMapWindow;
    QPointer<CEntityPicker> m_pEntityPicker;
    QPointer<CEntityReport> m_pEntityReport;
    std::weak_ptr<OpenMap_t> m_pPreviousMap;
    std::array<QAction *, 4> m_DocumentMenus{};
    QToolBar *m_pMapViewBar{};
    QToolBar *m_pOperations{};
    QToolBar *m_pToolPalette{};
    QToolBar *m_pBuildingBar{};
    QAction *m_pUndo{};
    QAction *m_pRedo{};
    QAction *m_pRepeatMapExport{};
    QAction *m_pCut{};
    QAction *m_pCopy{};
    QAction *m_pPaste{};
    QAction *m_pPasteSpecial{};
    QAction *m_pRemove{};
    QAction *m_pCarve{};
    QAction *m_pHollow{};
    QAction *m_pCreatePrefabAction{};
    QAction *m_pSnapToGrid{};
    QAction *m_pSnapIndividually{};
    QAction *m_pInvertVisible{};
    QAction *m_pMerge{};
    QAction *m_pTransform{};
    QAction *m_pDisableHistory{};
    QAction *m_pTextureLock{};
    QAction *m_pPreviewMotion{};
    QAction *m_pViewModel{};
    QAction *m_pReloadModel{};
    QAction *m_pPreviewScript{};
    QPointer<QDialog> m_pScriptDialog;
    std::weak_ptr<OpenMap_t> m_pScriptMap;
    QAction *m_pNullFaces{};
    QAction *m_pTransparentNullFaces{};
    qint64 m_iNullTextureKey = -1;
    QStringList m_NullToolDirectories;
    QImage m_ToolNullImage;
    QAction *m_pDefaultTextureAlignment{};
    QAction *m_pSelectByHandles{};
    QAction *m_pAutomaticSelection{};
    QAction *m_pApplyTexture{};
    QAction *m_pReplaceTexturesAction{};
    QAction *m_pManageVISGroups{};
    QAction *m_pObjectProperties{};
    bool m_bFollowPropertiesOnRelease{};
    QAction *m_pTieEntity{};
    QAction *m_pReturnToWorld{};
    QAction *m_pClearSelection{};
    QAction *m_pCenter{};
    QAction *m_pCenterCamera{};
    QAction *m_pHideSelected{};
    QAction *m_pIgnoreGroups{};
    QAction *m_pGroupObjects{};
    QAction *m_pUngroupObjects{};
    QAction *m_pHideUnselected{};
    QAction *m_pAssignVISGroup{};
    QAction *m_pShowAllGroups{};
    QAction *m_pMoveToGroup{};
    QAction *m_pQuickHide{};
    QAction *m_pFlipDecal{};
    QAction *m_pQuickHideUnselected{};
    QAction *m_pRestoreHidden{};
    QAction *m_pCordonEnabled{};
    QAction *m_pHideItems{};
    QAction *m_pHideUnknown{};
    QAction *m_pHidePaths{};
    QList<QAction *> m_PathActions;
    QAction *m_pBevelPath{};
    QAction *m_pTrackCamera{};
    void PreviewTrain( CMapWindow &Window, bool bCamera = false );
    void EditPathCorner( CMapWindow &Window, bool bCurve = false );
    QAction *m_pShowConnections{};
    QAction *m_pManagerConnections{};
    QAction *m_pGrid{};
    QAction *m_pSnap{};
    QAction *m_pCameraGrid{};
    QAction *m_pWorkplaneGrid{};
    QAction *m_pGizmoMove{};
    QAction *m_pGizmoRotate{};
    QAction *m_pGizmoScale{};
    QAction *m_pGizmoPivot{};
    QList<QAction *> m_BuildingActions;
    QAction *m_pGizmoMenu{};
    QAction *m_pFilterTextures{};
    QAction *m_pShowGizmo{};
    QAction *m_pAutosize{};
    QAction *m_pMaximize{};
    QAction *m_pLoadLayout{};
    QAction *m_pStatusVisible{};
    QAction *m_pCycleClip{};
    QAction *m_pThreePointClip{};
    QAction *m_pCycleVertex{};
    QAction *m_pSplitEdges{};
    QAction *m_pScaleVertices{};
    QAction *m_pWeldVertices{};
    QAction *m_pTriangulateFace{};
    QAction *m_pSnapVertex{};
    QPointer<QDialog> m_pVertexScaleDialog;
    std::array<QAction *, static_cast<std::size_t>( ViewTool::Extrude ) + 1> m_Tools{};
    std::array<QAction *, 3> m_TerrainAxes{};
    QAction *m_pTerrainFaceAxis{};
    QDialog *m_pTerrainPanel{};
    QPushButton *m_pHideTerrainMask{};
    TerrainBrushSettings_t m_TerrainBrush;
    std::function<void()> m_fnReloadTerrain;
    QAction *m_pLoadHulls{};
    QAction *m_pLoadPortals{};
    void InitializeTerrainBrushControls( QVBoxLayout *pPanel );
    void FocusTerrainViewport( QWidget *pEntered = nullptr );
    QComboBox *m_pObjectCategories{};
    QComboBox *m_pObjectTypes{};
    QCheckBox *m_pRandomYaw{};
    QFormLayout *m_pObjectForm{};
    QStyle *m_pMapControlStyle{};
    bool m_bCheckLegacySidebarWidth{};
    CSidebarLayout *m_pSidebar{};
    QSpinBox *m_pPrimitiveSides{};
    QComboBox *m_pSphereCountMode{};
    QCheckBox *m_pReturnToBlock{};
    CPrimitivePanel *m_pPrimitivePanel{};
    QWidget *m_pPrimitiveButtons{};
    QPushButton *m_pCreatePrefab{};
    QListWidget *m_pFilters{};
    QTreeWidget *m_pAutoFilters{};
    std::array<QPushButton *, 3> m_SelectionLevels{};
    QPushButton *m_pApplyFilter{};
    QPushButton *m_pMarkFilter{};
    QPushButton *m_pPurgeFilter{};
    QComboBox *m_pTextureGroups{};
    QLabel *m_pTextureDimensions{};
    QComboBox *m_pTextures{};
    QLabel *m_pTexturePreview{};
    QDockWidget *m_pTextureDock{};
    std::optional<bool> m_TextureBarWasVisible;
    QDialog *m_pFaceSheet{};
    QAction *m_pShowFaceSheet{};
    FaceInspector *m_pFaceInspector{};
    QDockWidget *m_pMessagesDock{};
    QPlainTextEdit *m_pMessages{};
    QStringList m_LastDiagnostics;
    std::uint64_t m_iLastMessageDocument{};
    QLabel *m_pCoordinates{};
    QLabel *m_pZoom{};
    QLabel *m_pGridStatus{};
    int m_iNextMap = 1;
    std::size_t m_iNextIndependentIndex = 0;
    bool m_bUsedIndependentWindows = false;
    bool m_bQuitting = false;
};

}
