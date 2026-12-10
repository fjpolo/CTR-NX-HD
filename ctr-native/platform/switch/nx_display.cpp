// CTR-NX: ventana, variables de env.txt y medidor por imagen (nx_display.h).
// El ritmo de imagen lo marcan el reloj de VBlank de ctr-native (60 Hz, duerme y solo gira el último tramo) y la
// presentación de deko3d (intervalo 1: acquireImage espera a que la pantalla suelte una imagen), como en REO/BT3/BT4.
#include "nx_display.h"
#include "nx_threads.h"

#include <switch.h>

#include <cstdio>
#include <cstdlib>

namespace {
u64 g_lastCpuLog = 0;
} // namespace

extern "C" void *nxDisplayWindow(void) { return nwindowGetDefault(); }

extern "C" int nxEnvInt(const char *name, int fallback)
{
	const char *v = std::getenv(name);
	if (!v || !*v)
		return fallback;
	return std::atoi(v);
}

extern "C" void nxPerfFrame(void)
{
	const u64 now = armGetSystemTick();
	if (!g_lastCpuLog)
		g_lastCpuLog = now;
	if (armTicksToNs(now - g_lastCpuLog) >= 10000000000ull)
	{
		g_lastCpuLog = now;
		nxThreadsLog();
	}
}
