// CTR-NX: modo de prueba automática (para Ryujinx o la consola), solo si env.txt lo pide. Sin esas variables no hace
// nada y el juego no lo nota.
//
//   CTR_NX_AUTOKEYS="t:BOTÓN[:duración] ..."   pulsaciones a los t segundos desde el arranque (duración 0.15 s)
//   CTR_NX_AUTOREPEAT="BOTÓN:periodo:desde[:hasta]"  pulsa BOTÓN cada periodo s
//   CTR_NX_DUMP="every:P[:desde[:hasta]]" o "t1,t2,..."  vuelca la imagen presentada (1280x720) y la VRAM del PS1
//                                           (1024x512) a sdmc:/switch/ctr-nx/dump/*.bmp
// BOTÓN: A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT (los de la Switch; B = Cruz, A = Círculo, PLUS = Start).
#include "nx_display.h"

#include <switch.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

namespace
{

struct Press
{
	double t, dur;
	u64 mask;
};

Press g_presses[256];
int g_pressCount = 0;
u64 g_repeatMask = 0;
double g_repeatPeriod = 0, g_repeatFrom = 0, g_repeatUntil = 1e30;

double g_dumpTimes[128];
int g_dumpCount = 0, g_dumpNext = 0;
double g_dumpEvery = 0, g_dumpFrom = 0, g_dumpUntil = 1e30, g_dumpLast = -1e30;
bool g_dumpOn = false;

bool g_ready = false;
u64 g_start = 0;

u64 buttonMask(const char *name)
{
	static const struct
	{
		const char *name;
		u64 mask;
	} k[] = {{"A", HidNpadButton_A},       {"B", HidNpadButton_B},         {"X", HidNpadButton_X},
	         {"Y", HidNpadButton_Y},       {"L", HidNpadButton_L},         {"R", HidNpadButton_R},
	         {"ZL", HidNpadButton_ZL},     {"ZR", HidNpadButton_ZR},       {"PLUS", HidNpadButton_Plus},
	         {"MINUS", HidNpadButton_Minus}, {"UP", HidNpadButton_Up},     {"DOWN", HidNpadButton_Down},
	         {"LEFT", HidNpadButton_Left}, {"RIGHT", HidNpadButton_Right}};
	for (const auto &e : k)
		if (!strcasecmp(name, e.name))
			return e.mask;
	return 0;
}

double now()
{
	return double(armTicksToNs(armGetSystemTick() - g_start)) / 1e9;
}

void init()
{
	if (g_ready)
		return;
	g_ready = true;
	g_start = armGetSystemTick();
	if (const char *s = std::getenv("CTR_NX_AUTOKEYS"))
	{
		char buf[4096];
		std::snprintf(buf, sizeof buf, "%s", s);
		for (char *tok = std::strtok(buf, " "); tok && g_pressCount < 256; tok = std::strtok(nullptr, " "))
		{
			char *a = std::strchr(tok, ':');
			if (!a)
				continue;
			*a++ = 0;
			char *d = std::strchr(a, ':');
			double dur = 0.15;
			if (d)
			{
				*d++ = 0;
				dur = std::atof(d);
			}
			const u64 m = buttonMask(a);
			if (m)
				g_presses[g_pressCount++] = {std::atof(tok), dur, m};
		}
		std::fprintf(stderr, "[nx:auto] %d pulsaciones programadas\n", g_pressCount);
	}
	if (const char *s = std::getenv("CTR_NX_AUTOREPEAT"))
	{
		char buf[128];
		std::snprintf(buf, sizeof buf, "%s", s);
		char *p[4] = {buf, nullptr, nullptr, nullptr};
		for (int i = 1; i < 4; ++i)
		{
			p[i] = p[i - 1] ? std::strchr(p[i - 1], ':') : nullptr;
			if (p[i])
				*p[i]++ = 0;
		}
		g_repeatMask = buttonMask(p[0]);
		g_repeatPeriod = p[1] ? std::atof(p[1]) : 0;
		g_repeatFrom = p[2] ? std::atof(p[2]) : 0;
		g_repeatUntil = p[3] ? std::atof(p[3]) : 1e30;
	}
	if (const char *s = std::getenv("CTR_NX_DUMP"))
	{
		g_dumpOn = true;
		if (!std::strncmp(s, "every:", 6))
		{
			char buf[64];
			std::snprintf(buf, sizeof buf, "%s", s + 6);
			char *a = std::strchr(buf, ':');
			char *b = a ? std::strchr(a + 1, ':') : nullptr;
			if (a)
				*a++ = 0;
			if (b)
				*b++ = 0;
			g_dumpEvery = std::atof(buf);
			g_dumpFrom = a ? std::atof(a) : 0;
			g_dumpUntil = b ? std::atof(b) : 1e30;
		}
		else
		{
			char buf[1024];
			std::snprintf(buf, sizeof buf, "%s", s);
			for (char *tok = std::strtok(buf, ","); tok && g_dumpCount < 128; tok = std::strtok(nullptr, ","))
				g_dumpTimes[g_dumpCount++] = std::atof(tok);
		}
		mkdir(CTR_NX_ROOT "/dump", 0777);
		std::fprintf(stderr, "[nx:auto] volcados de imagen activos (%s)\n", s);
	}
}

bool writeBmp(const char *path, int w, int h, const u8 *bgra)
{
	FILE *f = std::fopen(path, "wb");
	if (!f)
		return false;
	const u32 dataBytes = u32(w) * u32(h) * 4u;
	u8 hdr[54] = {'B', 'M'};
	auto put32 = [&](int off, u32 v) { std::memcpy(hdr + off, &v, 4); };
	auto put16 = [&](int off, u16 v) { std::memcpy(hdr + off, &v, 2); };
	put32(2, 54 + dataBytes);
	put32(10, 54);
	put32(14, 40);
	put32(18, u32(w));
	put32(22, u32(-h)); // de arriba abajo
	put16(26, 1);
	put16(28, 32);
	put32(34, dataBytes);
	std::fwrite(hdr, 1, 54, f);
	std::fwrite(bgra, 1, dataBytes, f);
	std::fclose(f);
	return true;
}

u8 g_bmp[1280 * 720 * 4];

} // namespace

extern "C" unsigned long long nxAutoButtons(void)
{
	init();
	if (!g_pressCount && !g_repeatMask)
		return 0;
	const double t = now();
	u64 m = 0;
	for (int i = 0; i < g_pressCount; ++i)
		if (t >= g_presses[i].t && t < g_presses[i].t + g_presses[i].dur)
			m |= g_presses[i].mask;
	if (g_repeatMask && g_repeatPeriod > 0 && t >= g_repeatFrom && t < g_repeatUntil)
	{
		const double phase = t - g_repeatFrom;
		if (phase - double(long(phase / g_repeatPeriod)) * g_repeatPeriod < 0.12)
			m |= g_repeatMask;
	}
	return m;
}

extern "C" int nxAutoActive(void)
{
	init();
	return g_pressCount || g_repeatMask;
}

extern "C" int nxDumpEnabled(void)
{
	init();
	return g_dumpOn;
}

extern "C" int nxDumpDue(void)
{
	init();
	if (!g_dumpOn)
		return 0;
	const double t = now();
	if (g_dumpEvery > 0)
	{
		if (t >= g_dumpFrom && t < g_dumpUntil && t - g_dumpLast >= g_dumpEvery)
		{
			g_dumpLast = t;
			return 1;
		}
		return 0;
	}
	if (g_dumpNext < g_dumpCount && t >= g_dumpTimes[g_dumpNext])
	{
		++g_dumpNext;
		return 1;
	}
	return 0;
}

// rgba: imagen presentada (RGBA8, filas compactas). vram: la VRAM del PS1 en RG8 (5:5:5:1), 1024x512.
extern "C" void nxDumpWrite(const u8 *rgba, int w, int h, const u8 *vram)
{
	static int n = 0;
	const double t = now();
	char path[160];
	if (rgba && w * h * 4 <= int(sizeof g_bmp))
	{
		for (int i = 0; i < w * h; ++i)
		{
			g_bmp[i * 4 + 0] = rgba[i * 4 + 2];
			g_bmp[i * 4 + 1] = rgba[i * 4 + 1];
			g_bmp[i * 4 + 2] = rgba[i * 4 + 0];
			g_bmp[i * 4 + 3] = 255;
		}
		std::snprintf(path, sizeof path, CTR_NX_ROOT "/dump/%03d-%06.1fs-pantalla.bmp", n, t);
		writeBmp(path, w, h, g_bmp);
	}
	if (vram)
	{
		for (int i = 0; i < 1024 * 512; ++i)
		{
			const u16 px = u16(vram[i * 2] | (vram[i * 2 + 1] << 8));
			const u8 r = u8((px & 31) << 3), g = u8(((px >> 5) & 31) << 3), b = u8(((px >> 10) & 31) << 3);
			g_bmp[i * 4 + 0] = b;
			g_bmp[i * 4 + 1] = g;
			g_bmp[i * 4 + 2] = r;
			g_bmp[i * 4 + 3] = 255;
		}
		std::snprintf(path, sizeof path, CTR_NX_ROOT "/dump/%03d-%06.1fs-vram.bmp", n, t);
		writeBmp(path, 1024, 512, g_bmp);
	}
	std::fprintf(stderr, "[nx:auto] volcado %d a los %.1f s\n", n, t);
	++n;
}
