#version 440
#extension GL_GOOGLE_include_directive : require
#include "selection.glsl"

layout( binding = 1 ) uniform sampler2D material;
layout( binding = 2 ) uniform sampler2D lightAtlas;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
    vec4 grid;
    vec4 style;
    vec4 gridTransform;
    vec4 eyeTime;
    vec4 lightTransfer;
    vec4 materialFilter;
    vec4 orthoRay;
};

layout( location = 0 ) in vec2 texels;
layout( location = 1 ) flat in float tint;
layout( location = 2 ) in vec3 gridPosition;
layout( location = 3 ) flat in uint flags;
layout( location = 4 ) in vec3 worldDirection;
layout( location = 5 ) flat in vec4 modulation;
layout( location = 6 ) in vec2 lightUv;
layout( location = 0 ) out vec4 pixel;

vec2 skyCoordinates( vec3 dir )
{
    vec3 a = abs( dir );
    vec2 st;
    int face;

    if ( a.x >= a.y && a.x >= a.z )
    {
        face = dir.x > 0.0 ? 0 : 1;
        st = vec2( dir.x > 0.0 ? -dir.y : dir.y, -dir.z ) / a.x;
    }
    else if ( a.y >= a.z )
    {
        face = dir.y > 0.0 ? 3 : 2;
        st = vec2( dir.y > 0.0 ? dir.x : -dir.x, -dir.z ) / a.y;
    }
    else
    {
        face = dir.z > 0.0 ? 4 : 5;
        st = vec2( -dir.y, dir.z > 0.0 ? dir.x : -dir.x ) / a.z;
    }

    float side = float( textureSize( material, 0 ).x / 3 );
    vec2 tile = ( clamp( st * 0.5 + 0.5, 0.0, 1.0 ) * ( side - 1.0 ) + 0.5 ) / side;

    return ( vec2( face % 3, face / 3 ) + tile ) / vec2( 3.0, 2.0 );
}

vec3 sampledLight()
{
    if ( lightTransfer.z > 0.5 )
        return texture( lightAtlas, lightUv ).rgb;

    ivec2 size = textureSize( lightAtlas, 0 );
    vec2 position = clamp( lightUv * vec2( size ) - 0.5, vec2( 0 ), vec2( size - 1 ) );
    ivec2 low = ivec2( floor( position ) );
    ivec2 high = min( low + 1, size - 1 );
    vec2 weight = fract( position );

    vec3 top = mix( texelFetch( lightAtlas, low, 0 ).rgb,
                    texelFetch( lightAtlas, ivec2( high.x, low.y ), 0 ).rgb, weight.x );
    vec3 bottom = mix( texelFetch( lightAtlas, ivec2( low.x, high.y ), 0 ).rgb,
                       texelFetch( lightAtlas, high, 0 ).rgb, weight.x );

    return mix( top, bottom, weight.y );
}

vec4 transferTexel( vec4 color )
{
    if ( materialFilter.y > 0.5 )
        return color;

    bool xash = lightTransfer.z > 0.5;

    if ( color.a == 0.0 || ( xash && ( flags & 2048u ) != 0u ) )
        return color;

    vec3 channel = pow( clamp( color.rgb / color.a, 0.0, 1.0 ), vec3( lightTransfer.x ) );
    ivec3 palette = ivec3( floor( channel * 255.0 + 0.0001 ) );

    if ( !xash && ( flags & 2048u ) == 0u )
        palette |= palette >> 6;

    return vec4( vec3( palette ) * ( color.a / 255.0 ), color.a );
}

vec4 keyedFilterTexel( ivec2 position, ivec2 size, vec4 color )
{
    if ( color.a > 0.0 )
        return color;

    ivec3 sum = ivec3( 0 );
    int count = 0;

    for ( int y = -1; y <= 1; ++y )
    {
        for ( int x = -1; x <= 1; ++x )
        {
            ivec2 neighbor = ( position + ivec2( x, y ) + size ) % size;
            vec4 source = texelFetch( material, neighbor, 0 );

            if ( source.a > 0.0 )
            {
                sum += ivec3( round( 255.0 * transferTexel( source ).rgb ) );
                ++count;
            }
        }
    }

    return vec4( vec3( sum / max( 1, count ) ) / 255.0, 0.0 );
}

vec4 mipMaterial( vec2 uv )
{
    bool xash = lightTransfer.z > 0.5;

    if ( lightTransfer.w < 1.5 )
        return xash ? texture( material, uv ) : textureLod( material, uv, 0.0 );

    if ( materialFilter.x <= 1.0 )
        return texture( material, uv );

    vec2 size = vec2( textureSize( material, 0 ) );
    vec2 dx = dFdx( uv ) * size, dy = dFdy( uv ) * size;

    float xx = dot( dx, dx ), yy = dot( dy, dy ), xy = dot( dx, dy );
    float delta = length( vec2( xx - yy, 2.0 * xy ) );
    float major = sqrt( max( 0.0, 0.5 * ( xx + yy + delta ) ) );

    if ( major <= 1.0 )
        return textureLod( material, uv, 0.0 );

    float minor = max( 0.000001, abs( dx.x * dy.y - dx.y * dy.x ) / major );
    float limit = floor( materialFilter.x );
    float ratio = min( major / minor, limit );

    float samples = max( 1.0, xash ? ceil( ratio - 0.000001 ) : round( ratio ) );
    float lod = max( 0.0, log2( max( minor, major / limit ) ) );

    if ( !xash )
        lod = floor( lod ) + clamp( 2.0 * fract( lod ) - 0.5, 0.0, 1.0 );

    if ( samples <= 1.0 )
        return textureLod( material, uv, lod );

    vec2 axis = vec2( xy, major * major - xx );
    vec2 footprint = dot( axis, axis ) > 0.000001 ? normalize( axis ) : vec2( 1.0, 0.0 );
    vec2 direction = dx * footprint.x + dy * footprint.y;

    if ( xash )
        direction = abs( xy ) < 0.000001 && xx > yy ? dx : dy;

    vec2 stepUv = direction / ( size * ( xash ? samples + 1.0 : samples ) );
    vec4 value = vec4( 0.0 );

    for ( int i = 0; i < int( samples ); ++i )
        value += textureLod( material, uv + ( float( i ) + 0.5 - 0.5 * samples ) * stepUv, lod );

    return value / samples;
}

vec4 sampledMaterial( vec2 uv )
{
    if ( ( flags & 1024u ) == 0u )
        return texture( material, uv );

    if ( textureQueryLevels( material ) > 1 )
        return mipMaterial( uv );

    ivec2 size = textureSize( material, 0 );
    bool keyedPalette = ( flags & 2048u ) != 0u;

    if ( lightTransfer.w < 1.5 )
    {
        ivec2 nearest = ivec2( floor( fract( uv ) * vec2( size ) ) ) % size;
        vec4 color = transferTexel( texelFetch( material, nearest, 0 ) );

        return keyedPalette ? keyedFilterTexel( nearest, size, color ) : color;
    }

    vec2 position = fract( uv ) * vec2( size ) - 0.5;
    ivec2 base = ivec2( floor( position ) );
    ivec2 low = ( base + size ) % size;
    ivec2 high = ( low + 1 ) % size;
    vec2 weight = fract( position );
    ivec2 right = ivec2( high.x, low.y ), down = ivec2( low.x, high.y );

    vec4 a = transferTexel( texelFetch( material, low, 0 ) );
    vec4 b = transferTexel( texelFetch( material, right, 0 ) );
    vec4 c = transferTexel( texelFetch( material, down, 0 ) );
    vec4 d = transferTexel( texelFetch( material, high, 0 ) );

    if ( keyedPalette && min( min( a.a, b.a ), min( c.a, d.a ) ) == 0.0 )
    {
        float coverage = mix( mix( a.a, b.a, weight.x ), mix( c.a, d.a, weight.x ), weight.y );

        if ( ( flags & 128u ) != 0u && coverage <= 0.25 )
            return vec4( 0.0 );

        a = keyedFilterTexel( low, size, a );
        b = keyedFilterTexel( right, size, b );
        c = keyedFilterTexel( down, size, c );
        d = keyedFilterTexel( high, size, d );
    }

    return mix( mix( a, b, weight.x ), mix( c, d, weight.x ), weight.y );
}

void main()
{
    vec3 span = style.w > 0.5 ? fwidth( gridPosition ) : vec3( 0 );
    bool sky = ( flags & 64u ) != 0u;
    vec2 coords = texels;

    if ( ( flags & 512u ) != 0u && eyeTime.w >= 0.0 )
        coords += 8.0 * sin( coords.yx * 0.049087385 + eyeTime.w );

    vec2 uv = sky ? skyCoordinates( worldDirection ) : coords / vec2( textureSize( material, 0 ) );
    vec4 texel = sampledMaterial( uv );
    bool keyed = ( flags & 128u ) != 0u;
    bool litMaterial = ( flags & 1024u ) != 0u;

    if ( ( keyed && ( litMaterial ? texel.a <= 0.25 : texel.a < 0.5 ) ) || modulation.a <= 0.0 )
        discard;

    if ( style.w > 0.5 )
    {
        vec3 distances = abs( gridPosition - round( gridPosition / grid.x ) * grid.x );
        bvec3 lines = lessThanEqual( distances, 0.5 * span );

        if ( lines.x && ( flags & 1u ) != 0u )
        {
            pixel = vec4( 1, 0, 0, 1 );

            return;
        }

        if ( lines.y && ( flags & 2u ) != 0u )
        {
            pixel = vec4( 0, 1, 0, 1 );

            return;
        }

        if ( lines.z && ( flags & 4u ) != 0u )
        {
            pixel = vec4( 0, 0, 1, 1 );

            return;
        }

        if ( style.w > 1.5 )
            discard;
    }

    vec3 shade = ( flags & 256u ) != 0u ? vec3( 1.0 ) : texel.rgb;

    if ( keyed && !litMaterial )
        shade /= max( texel.a, 0.001 );

    shade *= modulation.rgb * ( sky ? 1.0 : abs( tint ) );

    if ( ( flags & 1024u ) != 0u )
    {
        vec3 light = lightTransfer.w > 0.5 ? sampledLight() * lightTransfer.y : vec3( 0.0 );

        if ( materialFilter.y > 0.5 )
        {
            vec3 squared = light * light;
            vec3 radiance = squared / max( vec3( 1.0 / 65536.0 ), 1.0 - squared );
            vec3 albedo = pow( clamp( shade, 0.0, 1.0 ), vec3( 2.2 ) );
            shade = pow( 1.0 - exp( -radiance * albedo ), vec3( 1.0 / 2.2 ) );
        }
        else
        {
            shade *= light;
        }
    }

    if ( ( flags & 8u ) != 0u )
        shade = mix( shade, vec3( 0.82 ), 0.30 );
    else if ( ( flags & 16u ) != 0u )
        shade = selectionFill( shade.r );
    else if ( ( flags & 32u ) != 0u )
        shade = selectionFill( abs( tint ) );
    else if ( tint < 0.0 )
        shade = mix( shade, vec3( 1.0, 0.28, 0.1 ), 0.42 );

    pixel = vec4( shade, modulation.a );
}
