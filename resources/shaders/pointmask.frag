#version 440

layout( binding = 1 ) uniform sampler2D image;
layout( location = 0 ) in vec2 uv;
layout( location = 2 ) flat in float cutout;
layout( location = 0 ) out vec4 pixel;

void main()
{
    if ( cutout < 0.0 && ( any( lessThan( uv, vec2( 0.0 ) ) ) || any( greaterThan( uv, vec2( 1.0 ) ) ) ) )
        discard;

    vec4 texel = texture( image, uv );
    bool masked = cutout == 1.0 || cutout == 2.0 || cutout == 4.0;
    bool additive = cutout == -2.0 || cutout >= 3.0;

    if ( texel.a < ( masked ? 0.5 : 0.025 ) || ( additive && max( max( texel.r, texel.g ), texel.b ) < 0.01 ) )
        discard;

    pixel = vec4( 1.0 );
}
