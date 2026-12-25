#version 330 core
in vec2 texCoord;
uniform sampler2D texY, texU, texV;
uniform int uSrgbToP3;
out vec4 outColor;

vec3 srgbToLinear(vec3 c) {
    vec3 lo = c / 12.92;
    vec3 hi = pow(max((c + 0.055) / 1.055, vec3(1e-6)), vec3(2.4));
    return mix(lo, hi, step(vec3(0.04045), c));
}

vec3 linearToSrgb(vec3 c) {
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(max(c, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055;
    return mix(lo, hi, step(vec3(0.0031308), c));
}

void main() {
    float y = texture(texY, texCoord).r - (16.0 / 255.0);
    float u = texture(texU, texCoord).r - (128.0 / 255.0);
    float v = texture(texV, texCoord).r - (128.0 / 255.0);
    vec3 rgb = clamp(vec3(
        1.164 * y + 1.596 * v,
        1.164 * y - 0.392 * u - 0.813 * v,
        1.164 * y + 2.017 * u
    ), 0.0, 1.0);
    if (uSrgbToP3 != 0) {
        const mat3 SRGB_TO_P3_MATRIX = mat3(
            0.822462, 0.033194, 0.017083,
            0.177538, 0.966806, 0.072397,
            0.000000, 0.000000, 0.910520
        );
        vec3 linear = clamp(SRGB_TO_P3_MATRIX * srgbToLinear(rgb), 0.0, 1.0);
        rgb = linearToSrgb(linear);
    }
    outColor = vec4(rgb, 1.0);
}
