#version 330 core
uniform int uMirror;
out vec2 texCoord;

void main() {
    float x = float(gl_VertexID / 2) * 2.0 - 1.0;
    float y = float(gl_VertexID % 2) * 2.0 - 1.0;
    gl_Position = vec4(x, y, 0.0, 1.0);
    float tx = (x + 1.0) * 0.5;
    if (uMirror != 0) tx = 1.0 - tx;
    texCoord = vec2(tx, (1.0 - y) * 0.5);
}
