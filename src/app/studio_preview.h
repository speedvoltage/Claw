#pragma once

#include "core/geometry.h"

#include <QByteArrayView>
#include <QImage>
#include <QString>
#include <QVector3D>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace pble
{
    struct StudioVertex_t
    {
        QVector3D vecPosition;
        QPoint Texel;
        QVector3D vecNormal;
        std::uint8_t iBone{};
        std::uint8_t iNormalBone{};
    };

    struct StudioMesh_t
    {
        int iMaterial{};
        std::vector<StudioVertex_t> Triangles;
        std::vector<std::uint8_t> EdgeMasks{};
    };

    struct StudioBodyPart_t
    {
        int iBase{};
        std::vector<std::vector<StudioMesh_t>> Models;
    };

    struct StudioTexture_t
    {
        QImage Image;
        bool bMasked{};
        bool bFullbright{};
        bool bAdditive{};
        bool bFlatShade{};
    };

    struct PosedStudioVertex_t
    {
        Vec3 vecPosition;
        QPoint Texel;
        double dblLight;
    };

    std::array<PosedStudioVertex_t, 3> PoseStudioTriangle( std::span<const StudioVertex_t, 3> TriangleValue,
                                                           const std::vector<BrushTransform_t> &Pose, const StudioTexture_t *pTexture );

    struct StudioBone_t
    {
        int iParent{};
        Vec3 vecPosition;
        Vec3 angAngles;
        Vec3 vecPositionScale;
        Vec3 angAngleScale;
        std::optional<Bounds_t> VertexBounds;
    };

    struct StudioChannel_t
    {
        int iBone{};
        int iAxis{};
        std::vector<std::int16_t> Samples;
    };

    struct StudioSequence_t
    {
        QString strLabel;
        double dblFPS{};
        int nFrames{};
        int iMotionBone{};
        int iMotionFlags{};
        bool bLoop{};
        bool bAvailable{};
        std::vector<StudioChannel_t> Channels;
        int iActivity{};
        std::optional<Bounds_t> Bounds;
    };

    struct StudioPreview_t
    {
        Bounds_t Bounds;
        std::vector<StudioBodyPart_t> BodyParts;
        std::vector<StudioTexture_t> Textures;
        std::vector<std::vector<int>> Skins;
        std::size_t nBytes{};
        std::vector<StudioBone_t> Bones;
        std::vector<StudioSequence_t> Sequences;

        int SequenceIndex( QStringView strName, int iFallback = 0 ) const;
    };

    struct PointStudioView_t
    {
        std::shared_ptr<const StudioPreview_t> pPreview;
        BrushTransform_t Rotation;
        int iBody{};
        int iSkin{};
        int iSequence{};
        double dblInitialFrame{};
        double dblFrameRate = 1;
        double dblScale = 1;
        Vec3 vecTint{ 1, 1, 1 };
        double dblOpacity = 1;
        int iRenderMode{};

        double SequenceFrame( double dblSeconds ) const;
        bool AnimatesAfter( double dblSeconds ) const;
        std::vector<BrushTransform_t> Pose( double dblSeconds ) const;
        Bounds_t PosedBounds( const std::vector<BrushTransform_t> &Pose, Vec3 vecOrigin ) const;
        std::optional<Bounds_t> AnimationBounds( Vec3 vecOrigin ) const;

        template <typename Visitor>
        void VisitMeshes( Visitor fnVisit ) const
        {
            if ( !pPreview )
                return;

            for ( const auto &Part : pPreview->BodyParts )
            {
                const auto &Model = Part.Models[( iBody / Part.iBase ) % Part.Models.size()];

                for ( const auto &Mesh : Model )
                {
                    const StudioTexture_t *pTexture = nullptr;

                    if ( !pPreview->Skins.empty() )
                    {
                        const auto &Mapping = pPreview->Skins[std::size_t( iSkin ) < pPreview->Skins.size() ? iSkin : 0];

                        if ( std::size_t( Mesh.iMaterial ) < Mapping.size() )
                            pTexture = &pPreview->Textures[Mapping[Mesh.iMaterial]];
                    }

                    fnVisit( Mesh, pTexture );
                }
            }
        }
    };

    constexpr qsizetype MAX_STUDIO_FILE_BYTES = 32 * 1024 * 1024;
    using StudioGroupLoader = std::function<QByteArray( int )>;
    std::shared_ptr<const StudioPreview_t> ReadStudioPreview( QByteArrayView Model, QByteArrayView Companion = {},
                                                              const StudioGroupLoader &fnLoadGroup = {} );
    using StudioCompanionFinder = std::function<QString( const QString & )>;
    std::shared_ptr<const StudioPreview_t> ReadStudioPreviewFile( const QString &strAbsoluteFile,
                                                                  const StudioCompanionFinder &fnFindCompanion = {} );
}
