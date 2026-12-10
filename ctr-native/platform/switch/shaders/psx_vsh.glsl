#version 460
// CTR-NX: vértices PS1 (GrVertex de native_renderer_types.h). Igual que GTE_VERTEX_SHADER de native_renderer.c.
layout(location = 0) in vec4 a_position; // x, y, page, clut (s16, sin normalizar)
layout(location = 1) in vec4 a_texcoord; // u, v, brillo, dither (u8, sin normalizar)
layout(location = 2) in vec4 a_color;    // rgba (u8 normalizado)
layout(location = 3) in vec4 a_extra;    // desplazamiento de texcoord (s8)

layout(std140, binding = 0) uniform Params
{
	mat4 Projection;
	vec4 texelSize;
	ivec4 flags; // x bilineal, y pasada STP, z máscara, w salida STP
};

layout(location = 0) out vec4 v_texcoord;
layout(location = 1) out vec4 v_color;
layout(location = 2) flat out vec4 v_page_clut; // igual en los 3 vértices: sin interpolar (exacto en la GPU)
layout(location = 3) out vec2 v_ditherCoord;

const vec2 c_UVFudge = vec2(0.00025, 0.00025);

void main()
{
	v_ditherCoord = a_position.xy;
	v_texcoord = a_texcoord;
	v_texcoord.xy += a_extra.xy * 0.5;
	v_color = a_color;
	v_color.xyz *= a_texcoord.z;
	v_page_clut.x = fract(a_position.z / 16.0) * 1024.0;
	v_page_clut.y = floor(a_position.z / 16.0) * 256.0;
	v_page_clut.z = fract(a_position.w / 64.0);
	v_page_clut.w = floor(a_position.w / 64.0) / 512.0;
	v_page_clut.xy += c_UVFudge;
	v_page_clut.zw += c_UVFudge;
	gl_Position = Projection * vec4(a_position.xy, 0.0, 1.0);
}
