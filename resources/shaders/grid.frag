#version 440

layout( location = 0 ) out vec4 pixel;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
    vec4 grid;
    vec4 style;
    vec4 gridTransform;
};

float coverage( vec2 lineAt, vec2 pixelAt, bool dotted )
{
    vec2 linePixel = vec2( ceil( lineAt.x ) - 1.0, floor( lineAt.y ) );
    vec2 line = vec2( equal( linePixel, pixelAt ) );

    return dotted ? line.x * line.y : max( line.x, line.y );
}

vec2 gridToPixel( vec2 world )
{
    return fma( world - gridTransform.xy, gridTransform.zw, pixelScale.zw * 0.5 );
}

float gridLevel( float interval, vec2 world, vec2 pixelAt, float pixelsPerUnit, bool dotted )
{
    if ( interval <= 0.0 )
        return 0.0;

    vec2 nearestLine = round( world / interval ) * interval;
    float visibility = smoothstep( 0.7, 2.0, interval * pixelsPerUnit );

    return coverage( gridToPixel( nearestLine ), pixelAt, dotted ) * visibility;
}

void main()
{
    vec2 pixelAt = floor( gl_FragCoord.xy );
    vec2 world = gridTransform.xy + ( gl_FragCoord.xy - pixelScale.zw * 0.5 ) / gridTransform.zw;
    float pixelsPerUnit = min( abs( gridTransform.z ), abs( gridTransform.w ) );
    bool dotted = style.z > 0.5;
    float ordinary = gridLevel( grid.x, world, pixelAt, pixelsPerUnit, dotted );
    float highlighted = gridLevel( grid.y, world, pixelAt, pixelsPerUnit, dotted );
    float level64 = gridLevel( grid.z, world, pixelAt, pixelsPerUnit, dotted );
    float ordinaryGray = min( 255.0, floor( 270.0 * style.y + 0.001 ) ) / 255.0;
    float highlightGray = min( 255.0, floor( 400.0 * style.y + 0.001 ) ) / 255.0;
    float value = max( ordinary * ordinaryGray, max( highlighted, level64 ) * highlightGray );
    float axis = coverage( gridToPixel( vec2( 0.0 ) ), pixelAt, false );
    vec3 neutral = vec3( mix( style.x, 1.0 - style.x, value ) );
    pixel = vec4( mix( neutral, vec3( 0.0, 100.0 / 255.0, 100.0 / 255.0 ), axis ), 1.0 );
}
