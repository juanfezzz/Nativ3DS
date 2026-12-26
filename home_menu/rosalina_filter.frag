#version 450
// The Rosalina screen filters: per screen, c' = (contrast * white point * c) ^ gamma, then inverted
layout(location = 0) in vec4 color;
layout(location = 1) in vec2 uv;
layout(location = 0) out vec4 result;
layout(set = 2, binding = 0) uniform sampler2D picture;
layout(set = 3, binding = 0) uniform Filters {
    vec4 lower;    // the lower screen's rectangle, in the window (0 to 1): left, top, right, bottom
    vec4 scale[2]; // rgb; a: 1 inverts
    vec4 gamma[2]; // rgb; a: saturation
};
void main() {
    int s = uv.x >= lower.x && uv.y >= lower.y && uv.x < lower.z && uv.y < lower.w ? 1 : 0;
    vec3 c = texture(picture, uv).rgb;
    c = clamp(mix(vec3(dot(c, vec3(0.299, 0.587, 0.114))), c, gamma[s].a), 0.0, 1.0) * scale[s].rgb;
    c = min(pow(max(c, vec3(0.0)), max(gamma[s].rgb, vec3(0.0001))), vec3(1.0));
    result = vec4(mix(c, 1.0 - c, scale[s].a), 1.0) * color;
}
