#version 460
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec4 a_color;
layout(location = 3) in vec2 a_uv;
layout(location = 4) in vec4 a_meta; // x: tpage, y: clut, z: flags, w: pad

layout(std140, binding = 0) uniform World3DUbo
{
	mat4 u_viewProj;
	vec4 u_camPos;
	vec4 u_sunDir;
	vec4 u_fogColor;
};

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec4 v_color;
layout(location = 3) out vec2 v_uv;
layout(location = 4) flat out vec4 v_meta;

void main()
{
	v_worldPos = a_pos;
	v_normal = normalize(a_normal);
	v_color = a_color;
	v_uv = a_uv;
	v_meta = a_meta;
	gl_Position = u_viewProj * vec4(a_pos, 1.0);
}

