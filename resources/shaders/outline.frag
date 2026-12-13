#version 440

layout( binding = 0 ) uniform sampler2D mask;
layout( location = 0 ) out vec4 pixel;

void main()
{
    ivec2 size = textureSize( mask, 0 );
    ivec2 p = ivec2( gl_FragCoord.xy );

    if ( texelFetch( mask, p, 0 ).r > 0.5 )
        discard;

    float edge = 0.0;

    for ( int y = -2; y <= 2; ++y )
        for ( int x = -2; x <= 2; ++x )
            if ( x * x + y * y <= 4 )
                edge = max( edge, texelFetch( mask, clamp( p + ivec2( x, y ), ivec2( 0 ), size - 1 ), 0 ).r );

    if ( edge < 0.5 )
        discard;

    pixel = vec4( 1.0, 1.0, 0.0, 1.0 );
}
