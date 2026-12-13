#version 440

invariant gl_Position;

layout( location = 0 ) in vec3 position;
layout( location = 1 ) in vec2 coordinates;
layout( location = 2 ) in float light;
layout( location = 3 ) in vec3 gridOffsets;
layout( location = 4 ) in uint surfaceFlags;
layout( location = 5 ) in vec4 entityColor;
layout( location = 6 ) in float scrollSpeed;
layout( location = 7 ) in vec3 lightUvWave;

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

layout( location = 0 ) out vec2 texels;
layout( location = 1 ) flat out float tint;
layout( location = 2 ) out vec3 gridPosition;
layout( location = 3 ) flat out uint flags;
layout( location = 4 ) out vec3 worldDirection;
layout( location = 5 ) flat out vec4 modulation;
layout( location = 6 ) out vec2 lightUv;

void main()
{
    vec3 surface = position;

    if ( eyeTime.w >= 0.0 && lightUvWave.z != 0.0 )
    {
        float first = ( position.x + position.y + eyeTime.w * 160.0 ) * 0.024543693;
        float second = ( 5.0 * position.x - position.y + eyeTime.w * 171.0 ) * 0.024543693;
        float amplitude = position.z < eyeTime.z ? lightUvWave.z : -lightUvWave.z;
        surface.z += amplitude * ( 1.8 + sin( first ) + 0.8 * sin( second ) );
    }

    gl_Position = projectionView * vec4( surface, 1.0 );
    lightUv = lightUvWave.xy;
    texels = coordinates;

    if ( eyeTime.w >= 0.0 )
        texels.x -= scrollSpeed * eyeTime.w;

    worldDirection = orthoRay.w > 0.0 ? orthoRay.xyz : surface - eyeTime.xyz;
    modulation = entityColor;
    tint = light;

    vec3 origin = round( position - gridOffsets );
    gridPosition = gridOffsets + ( origin - round( origin / grid.x ) * grid.x );
    flags = surfaceFlags;
}
