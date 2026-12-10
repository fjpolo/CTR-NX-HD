// CTR-NX: hilos fijados a su núcleo y medidor de CPU (lección de REO/TMB/BT3/BT4/DON).
#include "nx_threads.h"

#include <switch.h>

#include <cstdio>
#include <cstring>

namespace {

struct Placement
{
	const char *name;
	int core;
	int prio; // Horizon: menor = más prioritario (el principal nace con 0x2C)
};

// Reparto como en BT3/BT4 (DBT-NX): el hilo principal del juego en el núcleo 0; el audio solo en el 1 (la SPU y el XA
// se mezclan en su hilo y no deben esperar al juego); en el 2 todo lo que toca la SD o vigila: lectura anticipada del
// disco (NxIo), vigilante (NxWatch) y registro (NxLog). El núcleo 3 es del sistema. Sin overclock ni modo boost.
constexpr Placement kPlacements[] = {
    {"CtrGame", 0, 0x2C},
    {"NxAudio", 1, 0x2A},
    {"NxIo", 2, 0x2B},
    {"NxWatch", 2, 0x3A},
    {"NxLog", 2, 0x3B},
};

struct Known
{
	char name[16];
	Handle handle;
	u64 lastTicks;
};
Known g_known[8];
int g_knownCount = 0;
Mutex g_knownLock;

} // namespace

extern "C" void nxThreadPinSelf(const char *name)
{
	for (const Placement &p : kPlacements)
	{
		if (std::strcmp(p.name, name) != 0)
			continue;
		const Result rc1 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, p.core, 1u << p.core);
		const Result rc2 = svcSetThreadPriority(CUR_THREAD_HANDLE, p.prio);
		std::fprintf(stderr, "[nx:core] %s -> núcleo %d prio 0x%X (rc 0x%X/0x%X)\n", name, p.core, p.prio, rc1, rc2);
		mutexLock(&g_knownLock);
		if (g_knownCount < 8)
		{
			Known &k = g_known[g_knownCount++];
			std::snprintf(k.name, sizeof(k.name), "%s", name);
			k.handle = threadGetCurHandle();
			k.lastTicks = 0;
		}
		mutexUnlock(&g_knownLock);
		return;
	}
	std::fprintf(stderr, "[nx:core] %s sin núcleo fijo\n", name);
}

extern "C" unsigned nxThreadHandle(const char *name)
{
	Handle h = INVALID_HANDLE;
	mutexLock(&g_knownLock);
	for (int i = 0; i < g_knownCount; ++i)
		if (std::strcmp(g_known[i].name, name) == 0)
			h = g_known[i].handle;
	mutexUnlock(&g_knownLock);
	return h;
}

extern "C" void nxThreadsLog(void)
{
	static u64 lastTick = 0;
	const u64 now = armGetSystemTick();
	const u64 span = lastTick ? now - lastTick : 0;
	lastTick = now;
	char line[256];
	int used = std::snprintf(line, sizeof(line), "[nx:cpu]");
	mutexLock(&g_knownLock);
	for (int i = 0; i < g_knownCount; ++i)
	{
		u64 ticks = 0;
		if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, g_known[i].handle, UINT64_MAX)))
			continue;
		const u64 delta = ticks - g_known[i].lastTicks;
		g_known[i].lastTicks = ticks;
		if (span && used < int(sizeof(line)) - 32)
			used += std::snprintf(line + used, sizeof(line) - used, " %s %.0f%%", g_known[i].name, 100.0 * double(delta) / double(span));
	}
	mutexUnlock(&g_knownLock);
	if (span)
		std::fprintf(stderr, "%s\n", line);
}
