#version 460
layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec4 v_color;
layout(location = 3) in vec2 v_uv;
layout(location = 4) flat in vec4 v_meta; // x: tpage, y: clut, z: flags, w: pad

layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D s_vram;
layout(binding = 1) uniform sampler2D s_hdAtlas;

layout(std140, binding = 0) uniform World3DUbo
{
	mat4 u_viewProj;
	vec4 u_camPos;   // xyz = camera pos, w = time
	vec4 u_sunDir;   // xyz = normalized sun dir, w = fogStart
	vec4 u_fogColor; // rgb = fog/sky color, w = fogEnd
};

vec2 VRAMAt(ivec2 p)
{
	ivec2 size = textureSize(s_vram, 0);
	return texelFetch(s_vram, clamp(ivec2(p.x & 1023, p.y & 511), ivec2(0), size - 1), 0).rg;
}

vec4 lut(vec2 rg)
{
	uint lo = uint(rg.x * 255.0 + 0.5);
	uint hi = uint(rg.y * 255.0 + 0.5);
	uint c = (hi << 8) | lo;
	return vec4(
		float((c & 31u) << 3),
		float(((c >> 5) & 31u) << 3),
		float(((c >> 10) & 31u) << 3),
		float(((c >> 15) & 1u) << 7)
	) / 255.0;
}

vec2 samplePSX(ivec2 t, int pageX, int pageY, int clutX, int clutY, int bits)
{
	if (bits == 0)
	{
		vec2 comp = VRAMAt(ivec2(pageX + (t.x >> 2), pageY + t.y));
		int index = t.x & 3;
		int word = int(((index >> 1) != 0 ? comp.y : comp.x) * 255.0 + 0.5);
		int entry = (index & 1) != 0 ? (word >> 4) : (word & 15);
		return VRAMAt(ivec2(clutX + entry, clutY));
	}
	else if (bits == 1)
	{
		vec2 comp = VRAMAt(ivec2(pageX + (t.x >> 1), pageY + t.y));
		int entry = int(((t.x & 1) != 0 ? comp.y : comp.x) * 255.0 + 0.5);
		return VRAMAt(ivec2(clutX + entry, clutY));
	}
	return VRAMAt(ivec2(pageX + t.x, pageY + t.y));
}

vec4 sampleSharpPSX(vec2 uv, int tpage, int clut, out float visible)
{
	int bits = (tpage >> 7) & 3;
	int pageX = (tpage & 15) * 64;
	int pageY = ((tpage >> 4) & 1) * 256;
	int clutX = (clut & 63) * 16;
	int clutY = (clut >> 6) & 511;

	// Edge-aware sharp-bilinear: keeps texel transitions crisp at close range without muddy blur
	vec2 px = uv - 0.5;
	vec2 fw = max(fwidth(px), vec2(0.02));
	vec2 f = clamp(fract(px) / min(fw, vec2(0.45)), 0.0, 1.0);
	f = f * f * (3.0 - 2.0 * f);

	ivec2 p = ivec2(floor(px));
	vec2 c11 = samplePSX(p, pageX, pageY, clutX, clutY, bits);
	vec2 c21 = samplePSX(p + ivec2(1, 0), pageX, pageY, clutX, clutY, bits);
	vec2 c12 = samplePSX(p + ivec2(0, 1), pageX, pageY, clutX, clutY, bits);
	vec2 c22 = samplePSX(p + ivec2(1, 1), pageX, pageY, clutX, clutY, bits);

	float v11 = float(c11.x + c11.y > 0.0);
	float v21 = float(c21.x + c21.y > 0.0);
	float v12 = float(c12.x + c12.y > 0.0);
	float v22 = float(c22.x + c22.y > 0.0);
	visible = mix(mix(v11, v21, f.x), mix(v12, v22, f.x), f.y);

	vec4 t11 = lut(c11);
	vec4 t21 = lut(c21);
	vec4 t12 = lut(c12);
	vec4 t22 = lut(c22);
	return mix(mix(t11, t21, f.x), mix(t12, t22, f.x), f.y);
}

float hash21(vec2 p)
{
	p = fract(p * vec2(123.34, 456.21));
	p += dot(p, p + 45.32);
	return fract(p.x * p.y);
}

float microNoise(vec2 p)
{
	vec2 i = floor(p);
	vec2 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	float a = hash21(i);
	float b = hash21(i + vec2(1.0, 0.0));
	float c = hash21(i + vec2(0.0, 1.0));
	float d = hash21(i + vec2(1.0, 1.0));
	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main()
{
	int flags = int(v_meta.z + 0.5);
	vec3 albedo = v_color.rgb * 2.0;
	if ((flags & 1) != 0)
	{
		if (v_meta.w > 0.5)
		{
			vec4 hd = texture(s_hdAtlas, v_uv);
			if (hd.a > 0.05)
			{
				albedo *= hd.rgb;
			}
		}
		else
		{
			float visible = 1.0;
			vec4 tex = sampleSharpPSX(v_uv, int(v_meta.x + 0.5), int(v_meta.y + 0.5), visible);
			if (visible > 0.01)
			{
				albedo *= tex.rgb;
			}
		}
	}

	bool isWater = (flags & 8) != 0;
	bool isKart = (flags & 4) != 0;
	vec3 N = normalize(v_normal);
	if (!gl_FrontFacing) { N = -N; }
	float dist = length(u_camPos.xyz - v_worldPos);
	float detailFade = clamp(1.0 - dist / 4500.0, 0.0, 1.0);
	if (isWater)
	{
		float t = u_camPos.w;
		vec2 wp1 = v_worldPos.xz * 0.018 + vec2(t * 0.42, t * 0.25);
		vec2 wp2 = v_worldPos.xz * 0.031 - vec2(t * 0.29, t * 0.48);
		float h0 = 0.5 * (microNoise(wp1) + microNoise(wp2));
		float hx = 0.5 * (microNoise(wp1 + vec2(0.14, 0.0)) + microNoise(wp2 + vec2(0.14, 0.0))) - h0;
		float hz = 0.5 * (microNoise(wp1 + vec2(0.0, 0.14)) + microNoise(wp2 + vec2(0.0, 0.14))) - h0;
		N = normalize(N + vec3(hx, 0.0, hz) * 1.85);
		vec3 waterTint = mix(vec3(0.05, 0.34, 0.56), vec3(0.16, 0.58, 0.78), h0);
		albedo = mix(albedo, waterTint, 0.72);
	}
	else if (!isKart && detailFade > 0.01)
	{
		vec2 dp = v_worldPos.xz * 0.055;
		float n0 = microNoise(dp);
		float nx = microNoise(dp + vec2(0.15, 0.0)) - n0;
		float nz = microNoise(dp + vec2(0.0, 0.15)) - n0;
		albedo *= 1.0 + (n0 - 0.5) * 0.16 * detailFade;
		N = normalize(N + vec3(nx, 0.0, nz) * (0.45 * detailFade));
	}
	vec3 V = normalize(u_camPos.xyz - v_worldPos);
	vec3 L = normalize(u_sunDir.xyz);
	vec3 H = normalize(L + V);

	// Hemisphere ambient + directional sun + Blinn-Phong specular + rim
	vec3 hemi = mix(vec3(0.28, 0.26, 0.34), vec3(0.75, 0.82, 0.92), N.y * 0.5 + 0.5);
	float ndotl = max(dot(N, L), 0.0);
	float wrapDiff = clamp(dot(N, L) * 0.55 + 0.45, 0.0, 1.0);
	float shininess = isWater ? 96.0 : (isKart ? 48.0 : 18.0);
	float specAmt = isWater ? 0.95 : (isKart ? 0.42 : 0.08);
	float spec = pow(max(dot(N, H), 0.0), shininess) * specAmt * step(0.0, ndotl);
	float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0) * (isKart ? 0.34 : 0.10);

	vec3 lit = albedo * (hemi * 0.48 + vec3(1.02, 0.98, 0.92) * wrapDiff * 0.65)
	         + vec3(1.0, 0.97, 0.90) * spec
	         + vec3(0.70, 0.85, 1.0) * rim;
	if (isWater)
	{
		float fresnel = pow(1.0 - max(dot(N, V), 0.0), 3.5);
		vec3 skyReflect = mix(vec3(0.32, 0.62, 0.88), max(u_fogColor.rgb, vec3(0.25, 0.45, 0.70)), 0.55);
		lit = mix(lit, skyReflect + vec3(1.0, 0.97, 0.90) * spec, clamp(fresnel * 0.72, 0.0, 0.80));
	}

	// Atmospheric distance fog
	float fogFactor = clamp((dist - u_sunDir.w) / max(u_fogColor.w - u_sunDir.w, 1.0), 0.0, 0.72);
	vec3 finalRgb = mix(lit, u_fogColor.rgb, fogFactor);

	// Subtle vibrance boost
	float luma = dot(finalRgb, vec3(0.299, 0.587, 0.114));
	finalRgb = clamp(mix(vec3(luma), finalRgb, 1.10), 0.0, 1.0);
	fragColor = vec4(finalRgb, 1.0);
}

