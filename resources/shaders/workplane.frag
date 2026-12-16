#version 440

layout( location = 0 ) in vec2 localPosition;
layout( location = 0 ) out vec4 pixel;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
    vec4 grid;
};

vec2 coverage( float interval, vec2 unitsPerPixel )
{
    vec2 nearest = round( localPosition / interval ) * interval;
    vec2 distancePixels = abs( localPosition - nearest ) / unitsPerPixel;
    vec2 visible = smoothstep( vec2( 4.0 ), vec2( 10.0 ), interval / unitsPerPixel );

    return visible * ( 1.0 - smoothstep( vec2( 0.0 ), vec2( 1.1 ), distancePixels ) );
}

void main()
{
    vec2 dx = dFdx( localPosition );
    vec2 dy = dFdy( localPosition );
    vec2 span = max( sqrt( dx * dx + dy * dy ), vec2( 0.000001 ) );
    float major = grid.y > grid.x ? grid.y : grid.x * 8.0;

    // Peter: Fade each family of parallel lines independently, keeping every level on the same lattice.
    vec2 detail = smoothstep( vec2( 4.0 ), vec2( 10.0 ), grid.x / span );
    vec2 lines = 0.24 * coverage( grid.x, span );
    lines = max( lines, mix( vec2( 0.24 ), vec2( 0.46 ), detail ) * coverage( major, span ) );
    lines = max( lines, 0.46 * coverage( major * 8.0, span ) );

    vec2 axes = 1.0 - smoothstep( vec2( 0.25 ), vec2( 1.35 ), abs( localPosition ) / span );
    vec3 tint = axes.y > axes.x ? vec3( 1.0, 0.46, 0.32 ) : vec3( 0.30, 0.95, 0.67 );
    float axis = max( axes.x, axes.y );
    float opacity = max( max( lines.x, lines.y ), 0.85 * axis );
    float horizon = 1.0 - smoothstep( 16.0, 96.0, max( span.x, span.y ) );

    pixel = vec4( mix( vec3( 0.86, 0.91, 1.0 ), tint, axis ), opacity * horizon );
}
