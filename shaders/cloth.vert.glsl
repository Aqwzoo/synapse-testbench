#version 300 es
precision highp float;

layout(location = 0) in vec3 a_position;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in float a_stress;

uniform mat4 u_viewProj;

out vec3 v_worldPos;
out vec3 v_normal;
out vec2 v_uv;
out float v_stress;

void main() {
    v_worldPos = a_position;
    v_normal = a_normal;
    v_uv = a_uv;
    v_stress = a_stress;
    gl_Position = u_viewProj * vec4(a_position, 1.0);
}
