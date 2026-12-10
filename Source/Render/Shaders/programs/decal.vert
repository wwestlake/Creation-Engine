#version 410 core
// Decal box: a unit cube (-0.5..0.5) made from gl_VertexID (36 vertices), placed by the decal's world matrix (size applied).
uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

const int kIndices[36] = int[36](0,2,1, 1,2,3, 4,5,6, 5,7,6, 0,1,4, 1,5,4, 2,6,3, 3,6,7, 0,4,2, 2,4,6, 1,3,5, 3,7,5);

void main() {
    int corner = kIndices[gl_VertexID];
    vec3 local = vec3(float(corner & 1), float((corner >> 1) & 1), float((corner >> 2) & 1)) - 0.5;
    gl_Position = uProjection * uView * uModel * vec4(local, 1.0);
}
