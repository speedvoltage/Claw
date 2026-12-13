#version 440
#extension GL_GOOGLE_include_directive : require
#include "selection.glsl"

layout( binding = 1 ) uniform sampler2D image;
layout( location = 0 ) in vec2 uv;
layout( location = 1 ) in vec4 tint;
layout( location = 2 ) flat in float cutout;
layout( location = 3 ) flat in float selection;
layout( location = 0 ) out vec4 pixel;

void main()
{
    if ( cutout < 0.0 && ( any( lessThan( uv, vec2( 0.0 ) ) ) || any( greaterThan( uv, vec2( 1.0 ) ) ) ) )
        discard;

    vec4 texel = texture( image, cutout == 5.0 ? vec2( uv.x, fract( uv.y ) ) : uv );

    if ( ( ( cutout == 1.0 || cutout == 2.0 || cutout == 4.0 ) && texel.a < 0.5 ) || texel.a == 0.0 )
        discard;

    pixel = vec4( texel.rgb / texel.a, texel.a ) * tint;

    if ( cutout == 2.0 || selection < -0.5 )
        pixel.rgb = tint.rgb;

    if ( selection > 0.5 )
        pixel.rgb = selectionFill( max( pixel.r, max( pixel.g, pixel.b ) ) );
}
