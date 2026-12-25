#version 440

layout( location = 0 ) in vec3 position;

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

void main()
{
    gl_Position = projectionView * vec4( position, 1.0 );
}
