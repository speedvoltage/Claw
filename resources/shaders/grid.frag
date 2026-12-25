#version 440

layout( location = 0 ) out vec4 pixel;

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
    vec4 background;
    vec4 minorGrid;
    vec4 majorGrid;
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
    vec3 base = mix( vec3( style.x ), background.rgb, background.a );
    vec3 minorLine = mix( vec3( mix( style.x, 1.0 - style.x, ordinaryGray ) ), minorGrid.rgb, minorGrid.a );
    vec3 majorLine = mix( vec3( mix( style.x, 1.0 - style.x, highlightGray ) ), majorGrid.rgb, majorGrid.a );
    float axis = coverage( gridToPixel( vec2( 0.0 ) ), pixelAt, false );

    // Peter: Leave the clear colour or reference image visible between grid lines.
    if ( max( max( ordinary, highlighted ), max( level64, axis ) ) == 0.0 )
        discard;

    vec3 neutral = mix( mix( base, minorLine, ordinary ), majorLine, max( highlighted, level64 ) );
    pixel = vec4( mix( neutral, vec3( 0.0, 100.0 / 255.0, 100.0 / 255.0 ), axis ), 1.0 );
}
