#version 460
// CTR-NX: todas las copias a pantalla completa de un rectángulo (sustituye a ctr_pack_shader y
// ctr_present_vram_shader de native_renderer.c y añade la presentación del objetivo de alta resolución).
//   mode 0: VRAM (RG8, 5:5:5:1) -> color RGBA con el bit 15 en alfa   (cargar objetivo / presentar)
//   mode 1: imagen RGBA -> VRAM empaquetada 5:5:5:1 en RG8              (StoreFrameBuffer / offscreen)
//   mode 2: imagen RGBA -> color (presentar el objetivo principal ya dibujado)
//   mode 3: color liso (rect.rgba)                                      (Clear)
layout(location = 0) in vec2 v_pos;
layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D s_src;

layout(std140, binding = 0) uniform Blit
{
	vec4 rect;   // modo 0: rectángulo de VRAM en píxeles (x, y, w, h); modo 3: color
	vec4 uvRect; // modos 1/2: región de la imagen de origen en UV (x, y, w, h)
	ivec4 mode;  // x modo, y voltear en vertical, z bilineal (modo 0)
};

vec4 decode(ivec2 packedBytes)
{
	int pixel = packedBytes.r | (packedBytes.g << 8);
	ivec3 color5 = ivec3(pixel & 31, (pixel >> 5) & 31, (pixel >> 10) & 31);
	ivec3 color8 = (color5 << 3) | (color5 >> 2);
	float stp = float((pixel >> 15) & 1);
	return vec4(vec3(color8) / 255.0, stp);
}

vec4 vramTexel(vec2 pixel)
{
	ivec2 p = clamp(ivec2(pixel), ivec2(0), ivec2(1023, 511));
	return decode(ivec2(texelFetch(s_src, p, 0).rg * 255.0 + 0.5));
}

void main()
{
	vec2 uv = v_pos;
	if (mode.y != 0)
	{
		uv.y = 1.0 - uv.y;
	}
	if (mode.x == 0)
	{
		vec2 sourcePixel = rect.xy + uv * rect.zw;
		if (mode.z != 0)
		{
			// Bilineal manual (la VRAM está empaquetada: no se puede filtrar en el muestreador).
			vec2 limit = rect.xy + rect.zw - vec2(1.0);
			vec2 P = sourcePixel - 0.5;
			vec2 f = fract(P);
			vec2 p0 = clamp(floor(P), rect.xy, limit);
			vec2 p1 = clamp(p0 + 1.0, rect.xy, limit);
			vec4 a = mix(vramTexel(p0), vramTexel(vec2(p1.x, p0.y)), f.x);
			vec4 b = mix(vramTexel(vec2(p0.x, p1.y)), vramTexel(p1), f.x);
			fragColor = mix(a, b, f.y);
		}
		else
		{
			fragColor = vramTexel(sourcePixel);
		}
	}
	else if (mode.x == 1)
	{
		ivec4 c = ivec4(texture(s_src, uvRect.xy + uv * uvRect.zw) * 255.0 + 0.5);
		int px16 = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10) | ((c.a >> 7) << 15);
		fragColor = vec4(float(px16 & 0xFF) / 255.0, float((px16 >> 8) & 0xFF) / 255.0, 0.0, 0.0);
	}
	else if (mode.x == 2)
	{
		vec2 tc = uvRect.xy + uv * uvRect.zw;
		vec3 col = texture(s_src, tc).rgb;
		if (mode.z == 2)
		{
			// Enhanced: subtle unsharp + vibrance boost
			vec2 px = 1.0 / vec2(textureSize(s_src, 0));
			vec3 blur = (texture(s_src, tc + vec2(px.x, 0.0)).rgb +
			             texture(s_src, tc - vec2(px.x, 0.0)).rgb +
			             texture(s_src, tc + vec2(0.0, px.y)).rgb +
			             texture(s_src, tc - vec2(0.0, px.y)).rgb) * 0.25;
			col = clamp(col + (col - blur) * 0.22, 0.0, 1.0);
			float luma = dot(col, vec3(0.299, 0.587, 0.114));
			col = clamp(mix(vec3(luma), col, 1.12), 0.0, 1.0);
		}
		else if (mode.z == 3)
		{
			// Classic CRT scanlines
			float scan = 0.85 + 0.15 * sin(gl_FragCoord.y * 3.14159265);
			col *= scan;
		}
		fragColor = vec4(col, 1.0);
	}
	else
	{
		fragColor = rect;
	}
}
