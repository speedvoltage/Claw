#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pble
{
    struct Vec2_t
    {
        double dblX{};
        double dblY{};

        bool operator==( const Vec2_t & ) const = default;
    };

    struct Vec3
    {
        double dblX{};
        double dblY{};
        double dblZ{};

        bool operator==( const Vec3 & ) const = default;
    };

    Vec3 operator+( Vec3 vecLeft, Vec3 vecRight );
    Vec3 operator-( Vec3 vecLeft, Vec3 vecRight );
    Vec3 operator*( Vec3 vecVector, double dblScalar );
    double Dot( Vec3 vecLeft, Vec3 vecRight );
    Vec3 Cross( Vec3 vecLeft, Vec3 vecRight );
    bool IsFinite( Vec3 vecVector );

    struct BrushTransform_t
    {
        Vec3 vecXAxis{ 1, 0, 0 };
        Vec3 vecYAxis{ 0, 1, 0 };
        Vec3 vecZAxis{ 0, 0, 1 };
        Vec3 vecOffset{};

        static BrushTransform_t Translation( Vec3 vecDelta );
        static BrushTransform_t Scaling( Vec3 vecFactors, Vec3 vecPivot = {} );
        static BrushTransform_t Rotation( Vec3 angDegrees, Vec3 vecPivot = {} );
        BrushTransform_t Around( Vec3 vecPivot ) const;
        BrushTransform_t Then( const BrushTransform_t &Next ) const;
        Vec3 Apply( Vec3 vecPoint ) const;

        bool operator==( const BrushTransform_t & ) const = default;
    };

    struct Plane_t
    {
        Vec3 vecNormal;
        double dblDistance{};

        std::optional<Plane_t> Unit() const;

        bool operator==( const Plane_t & ) const = default;
    };

    struct Bounds_t
    {
        Vec3 vecMins;
        Vec3 vecMaxs;

        static Bounds_t Between( Vec3 vecA, Vec3 vecB );
        void Include( Vec3 vecPoint );
        void Include( const Bounds_t &Other );

        bool operator==( const Bounds_t & ) const = default;
    };

    Bounds_t TransformBounds( Bounds_t Bounds, const BrushTransform_t &Transform );
    BrushTransform_t InverseOrthonormalFrame( const BrushTransform_t &Frame );

    struct TextureProjection_t
    {
        std::string strName;
        Vec3 vecUAxis{ 1, 0, 0 };
        Vec3 vecVAxis{ 0, -1, 0 };
        Vec2_t vecOffset{};
        Vec2_t vecScale{ 1, 1 };
        double dblRotation{};

        static TextureProjection_t ForNormal( Vec3 vecNormal );
        Vec2_t Texels( Vec3 vecPosition ) const;
        bool SurfaceDirections( Vec3 vecNormal, Vec3 &vecU, Vec3 &vecV ) const;
        std::optional<Vec3> ProjectionNormal() const;
        bool ValidForNormal( Vec3 vecNormal ) const;

        bool operator==( const TextureProjection_t & ) const = default;
    };

    struct FaceTextureChange_t
    {
        std::size_t iIndex;
        TextureProjection_t ProjectionValue;
    };

    struct FacePlane_t
    {
        Plane_t Plane;
        TextureProjection_t Texture;

        bool operator==( const FacePlane_t & ) const = default;
    };

    struct BrushFace_t
    {
        Plane_t Plane;
        TextureProjection_t Texture;
        std::vector<std::size_t> Winding;

        bool operator==( const BrushFace_t & ) const = default;
    };

    struct HalfSpaceIntersection_t
    {
        std::vector<std::size_t> Redundant;
        bool bBoundedWithoutVolume{};
    };

    class CBrush
    {
    public:
        CBrush( const CBrush & ) = default;

        CBrush( CBrush && ) noexcept = default;

        CBrush &operator=( const CBrush &Other );

        CBrush &operator=( CBrush && ) noexcept = default;

        static constexpr std::size_t MAX_FACES = 256;
        static constexpr std::size_t MAX_REDUNDANT_PLANES = MAX_FACES - 4;
        static constexpr std::size_t MAX_HALF_SPACES = MAX_FACES + MAX_REDUNDANT_PLANES;
        static std::optional<CBrush> FromBox( Vec3 vecMins, Vec3 vecMaxs );
        static std::optional<CBrush> FromPlanes( std::span<const FacePlane_t> Planes );
        static std::optional<CBrush> FromHalfSpaces( std::span<const FacePlane_t> Planes, HalfSpaceIntersection_t &ResultValue );
        static std::optional<CBrush> FromPlanes( std::span<const Plane_t> Planes );
        static std::optional<CBrush> FromHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces );
        static std::optional<CBrush> FromStoredHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces );
        std::optional<CBrush> Translated( Vec3 vecDelta ) const;
        std::optional<CBrush> Transformed( const BrushTransform_t &Transform, bool bTextureLock = false, bool bAdjustTextureScale = false ) const;
        std::optional<CBrush> WithTextureName( const std::string &strName ) const;
        std::optional<CBrush> WithFaceTextures( std::span<const FaceTextureChange_t> Changes ) const;

        const std::vector<Vec3> &Vertices() const
        {
            return m_Vertices;
        }

        const std::vector<BrushFace_t> &Faces() const
        {
            return m_Faces;
        }

        const Bounds_t &Bounds() const
        {
            return m_Bounds;
        }

        double Volume() const
        {
            return m_dblVolume;
        }

        bool operator==( const CBrush & ) const = default;

        bool HasSubdividedFaces() const
        {
            return m_bSubdividedFaces;
        }

    private:
        CBrush() = default;

        static std::optional<CBrush> BuildFromPlanes( std::span<const FacePlane_t> Planes, HalfSpaceIntersection_t *pResult );
        static std::optional<CBrush> BuildHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces,
                                                bool bStoredPlanes );

        std::vector<Vec3> m_Vertices;
        std::vector<BrushFace_t> m_Faces;
        Bounds_t m_Bounds;
        double m_dblVolume{};
        bool m_bSubdividedFaces{};
    };
}
