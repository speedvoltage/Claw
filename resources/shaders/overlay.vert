#version 440

layout( location = 0 ) in vec3 position;
layout( location = 1 ) in vec2 pixelOffset;
layout( location = 2 ) in vec3 color;
layout( location = 3 ) in vec4 lineStyle;

layout( std140, binding = 0 ) uniform Camera
{
    mat4 projectionView;
    vec4 pixelScale;
};

layout( location = 0 ) out vec4 tint;
layout( location = 1 ) noperspective out vec2 dash;

void main()
{
    gl_Position = projectionView * vec4( position, 1.0 );

    if ( lineStyle.z > 0.5 && gl_Position.w > 0.0 )
    {
        vec2 center = ( gl_Position.xy / gl_Position.w + 1.0 ) * 0.5 * pixelScale.zw;
        float size = lineStyle.z;
        vec2 corner = floor( center - 0.5 * size + 0.5 ) + step( vec2( 0.0 ), pixelOffset ) * size;
        gl_Position.xy = ( corner * 2.0 / pixelScale.zw - 1.0 ) * gl_Position.w;
    }
    else
    {
        gl_Position.xy += pixelOffset * pixelScale.xy * gl_Position.w;
    }

    tint = vec4( color, lineStyle.w );
    dash = lineStyle.xy;
}
