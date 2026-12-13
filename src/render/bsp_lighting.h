#pragma once

#include "geometry.h"
#include "game_engine.h"
#include "map_metadata.h"

#include <QString>

#include <array>
#include <map>
#include <memory>

namespace pble
{
    struct LightGamma_t
    {
        double dblGamma = 2.5;
        double dblLight = 2.5;
        double dblTexture = 2.0;
        double dblBrightness{};
        bool bOverbright{};
        GameEngine Engine{ GameEngine::GoldSrc };
        bool bClassicPreview{};

        double MaterialModulation() const;
    };

    std::array<unsigned char, 256> StyleZeroTransfer( const LightGamma_t &Settings );
    double ClassicDisplay( double dblRadiance );
    double PackClassicRadiance( double dblRadiance );
    double UnpackClassicRadiance( double dblPacked );

    using LightmapRGB = std::array<unsigned char, 3>;

    std::string LightStylePattern( int iStyle );
    std::string LightAppearance( const MapEntity_t &Entity, bool bCompiled );
    bool AnimatedPattern( std::string_view strPattern );
    int LightStyleValue( std::string_view strPattern, qint64 iTick );

    struct LightTransfer_t
    {
        explicit LightTransfer_t( const LightGamma_t &Gamma );
        unsigned char operator()( int iWeightedChannel ) const;
        std::array<unsigned char, 1024> Channel;
        int iScale;
        bool bClassicPreview{};
    };

    struct LightmapLayer_t
    {
        std::string strPattern;
        std::vector<LightmapRGB> Pixels;
    };

    struct StyledLightmap_t
    {
        int nWidth{};
        int nHeight{};
        std::vector<LightmapLayer_t> Layers;
        std::vector<LightmapRGB> Colors( const LightTransfer_t &Transfer, qint64 iTick ) const;
    };

    struct LightmapTap_t
    {
        int iX{};
        int iY{};
        float flFx{};
        float flFy{};
        Vec3 Sample( const std::vector<LightmapRGB> &Pixels, int nWidth, int nHeight ) const;
    };

    struct BSPLightFace_t
    {
        Plane_t Plane;
        Bounds_t Bounds;
        Vec3 vecU;
        Vec3 vecV;
        Vec2_t vecOffset;
        int iS{};
        int iT{};
        int nWidth{};
        int nHeight{};
        std::vector<Vec3> Winding;
        std::vector<LightmapRGB> Light;
        std::shared_ptr<const StyledLightmap_t> pAnimation;
    };

    class CBSPLighting
    {
    public:
        static std::shared_ptr<CBSPLighting> Read( const QString &strPath, const LightGamma_t &Gamma, const QByteArray &ExpectedHash = {} );
        std::vector<const BSPLightFace_t *> Patches( const CBrush &Brush, const BrushFace_t &Face, const std::string &strOwner ) const;
        static std::optional<Vec3> Sample( const std::vector<const BSPLightFace_t *> &Patches, Vec3 vecPoint, double dblPadding,
                                           const BSPLightFace_t **ppSource = nullptr, LightmapTap_t *pLocation = nullptr );

        size_t FaceCount() const
        {
            return m_nFaceCount;
        }

        QString m_strPreviewAdjustments;

    private:
        std::map<std::pair<std::string, std::string>, std::vector<BSPLightFace_t>> m_Surfaces;
        size_t m_nFaceCount{};
    };
}
