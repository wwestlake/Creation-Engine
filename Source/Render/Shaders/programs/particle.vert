#version 410 core
// Particle sprites: one instance per particle, a quad made from gl_VertexID (triangle strip).
layout(location = 0) in vec4 aPositionSize;   // world position, size (metres)
layout(location = 1) in vec4 aColour;         // linear colour (brightness applied), alpha
layout(location = 2) in vec4 aVelocityRotation;   // world velocity, rotation (radians)
layout(location = 3) in vec4 aExtra;          // flipbook frame
uniform mat4 uView;
uniform mat4 uProjection;
uniform vec3 uCameraPos;
uniform int uMode;          // 0 camera-facing, 1 stretched along velocity, 2 lying flat (horizontal)
uniform float uStretch;     // stretched: extra length per m/s
uniform vec2 uFlipbook;     // columns, rows

out vec2 vUv;
out vec4 vColour;
out vec3 vWorldPos;

void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) - 0.5;
    vec3 centre = aPositionSize.xyz;
    float size = aPositionSize.w;
    float c = cos(aVelocityRotation.w), s = sin(aVelocityRotation.w);
    vec3 world;
    vec3 velocity = aVelocityRotation.xyz;
    float speed = length(velocity);
    if (uMode == 1 && speed > 1e-3) {
        vec3 axis = velocity / speed;
        vec3 side = cross(axis, normalize(centre - uCameraPos));
        float sideLength = length(side);
        side = sideLength > 1e-4 ? side / sideLength : vec3(1.0, 0.0, 0.0);
        world = centre + side * (corner.x * size) + axis * (corner.y * (size + speed * uStretch));
    } else if (uMode == 2) {
        vec3 right = vec3(c, 0.0, s), forward = vec3(-s, 0.0, c);
        world = centre + (right * corner.x + forward * corner.y) * size;
    } else {
        vec3 right = vec3(uView[0][0], uView[1][0], uView[2][0]);
        vec3 up = vec3(uView[0][1], uView[1][1], uView[2][1]);
        vec2 r = vec2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
        world = centre + (right * r.x + up * r.y) * size;
    }
    float frame = aExtra.x;
    vec2 cell = vec2(mod(frame, uFlipbook.x), floor(frame / uFlipbook.x));
    vUv = (vec2(corner.x + 0.5, 0.5 - corner.y) + cell) / uFlipbook;
    vColour = aColour;
    vWorldPos = world;
    gl_Position = uProjection * uView * vec4(world, 1.0);
}
