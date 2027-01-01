// CTR-NX: fragmentos PS1. Se compila en 4 variantes (BITS = 4, 8, 16 o 32): variants.cmake antepone
// "#version 460" y "#define BITS n". Misma lógica que GPU_FRAGMENT_SAMPLE_SHADER de native_renderer.c; la tabla
// s_rgLut (5:5:5:1 -> RGBA8) se calcula aquí con enteros (mismos valores).
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in vec4 v_color;
layout(location = 2) flat in vec4 v_page_clut;
layout(location = 3) in vec2 v_ditherCoord;

layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D s_texture;

layout(std140, binding = 0) uniform Params
{
	mat4 Projection;
	vec4 texelSize;
	ivec4 flags; // x bilineal, y pasada STP, z máscara, w salida STP
};

const mat4 c_dither = mat4(
	-4.0,  +0.0,  -3.0,  +1.0,
	+2.0,  -2.0,  +3.0,  -1.0,
	-3.0,  +1.0,  -4.0,  +0.0,
	+3.0,  -1.0,  +2.0,  -2.0) / 255.0;

vec4 dither(vec4 color)
{
	if ((flags.x & 2) != 0) { return color; }
	ivec2 dc = ivec2(mod(floor(v_ditherCoord), 4.0));
	color.xyz += vec3(c_dither[dc.x][dc.y] * v_texcoord.w);
	return color;
}

#if BITS == 32

void main()
{
	vec2 tc = v_texcoord.xy * texelSize.xy + texelSize.xy * 0.5;
	vec4 color = texture(s_texture, tc);
	fragColor = dither(color * v_color);
	fragColor.a = float(flags.z);
}

#else

// Direccionamiento ENTERO (texelFetch): el texel de la VRAM y el índice dentro de él (nibble/byte) salen del mismo
// entero. Con coordenadas normalizadas y muestreo nearest (como el renderizador OpenGL) la GPU de la Switch caía a
// veces en el texel vecino en los bordes mientras el índice se calculaba con el otro: color equivocado del CLUT,
// "puntitos" por toda la imagen (en Ryujinx no se veían: allí la GPU del PC redondea distinto).
ivec2 pagePos() { return ivec2(floor(v_page_clut.xy + 0.5)); }
ivec2 clutPos() { return ivec2(floor(v_page_clut.zw * vec2(1024.0, 512.0) + 0.5)); }
// Los dibujos SIN textura usan también estos shaders (el formato de la tpage) con la textura blanca de 8x8 enlazada:
// la lectura se limita al tamaño real de la imagen. Fuera de rango, texelFetch devuelve 0 en la GPU de la Switch (el
// polígono se descartaba como transparente: en 0.1.4 desaparecieron Crash, la bandera, los recuadros...), mientras
// que Ryujinx lo ajusta al borde y no se veía el fallo.
vec2 VRAMAt(ivec2 p)
{
	ivec2 size = textureSize(s_texture, 0);
	return texelFetch(s_texture, clamp(ivec2(p.x & 1023, p.y & 511), ivec2(0), size - 1), 0).rg;
}
float _idx2(vec2 array, int idx) { return array[idx]; }

#if BITS == 4
vec2 samplePSX(vec2 tc)
{
	ivec2 t = ivec2(floor(tc + 0.0001));
	vec2 comp = VRAMAt(pagePos() + ivec2(t.x >> 2, t.y));
	int index = t.x & 3;
	int word = int(_idx2(comp, index >> 1) * 255.0 + 0.5);
	int entry = (index & 1) != 0 ? (word >> 4) : (word & 15);
	return VRAMAt(clutPos() + ivec2(entry, 0));
}
#elif BITS == 8
vec2 samplePSX(vec2 tc)
{
	ivec2 t = ivec2(floor(tc + 0.0001));
	vec2 comp = VRAMAt(pagePos() + ivec2(t.x >> 1, t.y));
	int entry = int(_idx2(comp, t.x & 1) * 255.0 + 0.5);
	return VRAMAt(clutPos() + ivec2(entry, 0));
}
#else
vec2 samplePSX(vec2 tc)
{
	return VRAMAt(pagePos() + ivec2(floor(tc + 0.0001)));
}
#endif

float sampledStp = 0.0;

// La tabla s_rgLut: (R, G) del texel -> color de 15 bits ampliado (c << 3) y bit 15 en alfa (<< 7).
vec4 lut(vec2 rg)
{
	uint lo = uint(rg.x * 255.0 + 0.5);
	uint hi = uint(rg.y * 255.0 + 0.5);
	uint c = (hi << 8) | lo;
	return vec4(float((c & 31u) << 3), float(((c >> 5) & 31u) << 3), float(((c >> 10) & 31u) << 3), float(((c >> 15) & 1u) << 7)) / 255.0;
}

float texelVisible(vec2 rg) { return float(rg.x + rg.y > 0.0); }
float stpWeight(vec2 rg) { return step(0.5, rg.y); }
bool discardForSemiTransPass(float visible, float stpVisible, float nonStpVisible)
{
	if (visible < 0.5) { return true; }
	if (flags.y == 1 && nonStpVisible < 0.5) { return true; }
	if (flags.y == 2 && stpVisible < 0.5) { return true; }
	return false;
}

vec4 bilinearTextureSample(vec2 P)
{
	vec2 rawFrac = fract(P);
	vec2 frac = clamp((rawFrac - 0.5) * 1.45 + 0.5, 0.0, 1.0);
	vec2 pixel = floor(P);
	vec2 C11 = samplePSX(pixel);
	vec2 C21 = samplePSX(pixel + vec2(1.0, 0.0));
	vec2 C12 = samplePSX(pixel + vec2(0.0, 1.0));
	vec2 C22 = samplePSX(pixel + vec2(1.0, 1.0));
	float v11 = texelVisible(C11);
	float v21 = texelVisible(C21);
	float v12 = texelVisible(C12);
	float v22 = texelVisible(C22);
	float s11 = v11 * stpWeight(C11);
	float s21 = v21 * stpWeight(C21);
	float s12 = v12 * stpWeight(C12);
	float s22 = v22 * stpWeight(C22);
	float n11 = v11 - s11;
	float n21 = v21 - s21;
	float n12 = v12 - s12;
	float n22 = v22 - s22;
	float w11 = (1.0 - frac.x) * (1.0 - frac.y);
	float w21 = frac.x * (1.0 - frac.y);
	float w12 = (1.0 - frac.x) * frac.y;
	float w22 = frac.x * frac.y;
	float axm = v11 * w11 + v21 * w21 + v12 * w12 + v22 * w22;
	float stp = s11 * w11 + s21 * w21 + s12 * w12 + s22 * w22;
	float nonStp = n11 * w11 + n21 * w21 + n12 * w12 + n22 * w22;
	sampledStp = stp;
	if (discardForSemiTransPass(axm, stp, nonStp)) { discard; }
	// Premultiplied alpha-aware blend + subtle diagonal anti-aliasing for HUD portraits & items
	vec4 c11 = lut(C11), c21 = lut(C21), c12 = lut(C12), c22 = lut(C22);
	float d1 = length(c11.rgb - c22.rgb);
	float d2 = length(c21.rgb - c12.rgb);
	if (d1 < 0.15 && d2 > 0.25 && v11 > 0.5 && v22 > 0.5)
	{
		float diag = clamp(1.0 - abs(rawFrac.x - rawFrac.y) * 2.0, 0.0, 1.0);
		vec4 dCol = mix(c11, c22, 0.5);
		vec4 base = (c11 * (v11 * w11) + c21 * (v21 * w21) + c12 * (v12 * w12) + c22 * (v22 * w22)) / max(axm, 0.001);
		vec4 t = mix(base, dCol, diag * 0.65);
		t.w = 1.0 - t.w;
		return t;
	}
	if (d2 < 0.15 && d1 > 0.25 && v21 > 0.5 && v12 > 0.5)
	{
		float diag = clamp(1.0 - abs((1.0 - rawFrac.x) - rawFrac.y) * 2.0, 0.0, 1.0);
		vec4 dCol = mix(c21, c12, 0.5);
		vec4 base = (c11 * (v11 * w11) + c21 * (v21 * w21) + c12 * (v12 * w12) + c22 * (v22 * w22)) / max(axm, 0.001);
		vec4 t = mix(base, dCol, diag * 0.65);
		t.w = 1.0 - t.w;
		return t;
	}
	vec4 t = (c11 * (v11 * w11) + c21 * (v21 * w21) + c12 * (v12 * w12) + c22 * (v22 * w22)) / max(axm, 0.001);
	t.w = 1.0 - t.w;
	return t;
}

vec4 nearestTextureSample(vec2 P)
{
	vec2 rg = samplePSX(P);
	float visible = texelVisible(rg);
	sampledStp = visible * stpWeight(rg);
	if (discardForSemiTransPass(visible, sampledStp, visible - sampledStp)) { discard; }
	vec4 t = lut(rg);
	t.w = 1.0 - t.w;
	return t;
}

void main()
{
	vec4 color = ((flags.x & 1) != 0) ? bilinearTextureSample(v_texcoord.xy) : nearestTextureSample(v_texcoord.xy);
	fragColor = dither(color * v_color);
	fragColor.a = (flags.z != 0 || (flags.w != 0 && sampledStp >= 0.5)) ? 1.0 : 0.0;
}

#endif
