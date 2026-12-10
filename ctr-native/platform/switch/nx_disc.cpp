// CTR-NX: lectura nativa del disco (assets/ctr-u.bin) con FsFile de libnx y lectura anticipada.
//
// ctr-native lee el BIN sector a sector (2352 bytes, fseek + fread): en la SD de la Switch cada lectura es una llamada
// IPC al servicio fs, y miles de ellas por carga se notan. Aquí el BIN se lee por bloques de 64 sectores (147 KB) a
// una caché propia de 24 bloques (3,4 MB, en .bss, fuera de la memoria del juego: lección de REO) y el hilo NxIo
// (núcleo 2) trae por adelantado los bloques siguientes al último leído. Las cargas de pista y el audio XA son
// secuenciales: el juego casi siempre encuentra el bloque ya en memoria.
#include "nx_display.h"
#include "nx_threads.h"

#include <switch.h>

#include <cstdio>
#include <cstring>

#ifndef CTR_NX_ROOT
#define CTR_NX_ROOT "sdmc:/switch/ctr-nx"
#endif

namespace {

constexpr u32 kSector = 2352;
constexpr u32 kChunkSectors = 64;
constexpr u32 kChunkBytes = kSector * kChunkSectors;
constexpr int kChunks = 24;
constexpr int kAhead = 3; // bloques que se piden por delante del leído
constexpr int kQueue = 16;

enum : u8
{
	kEmpty,
	kLoading,
	kReady
};

struct Chunk
{
	s64 index;
	u32 bytes; // bytes válidos (el último bloque del BIN puede ser más corto)
	u8 state;
	u64 lastUse;
};

alignas(0x1000) u8 g_data[kChunks][kChunkBytes];
Chunk g_chunk[kChunks];
FsFile g_file;
bool g_open = false;
s64 g_fileSize = 0;
u64 g_clock = 0;

Mutex g_lock;
CondVar g_changed; // un bloque cambió de estado
CondVar g_work;    // hay peticiones para NxIo
s64 g_queue[kQueue];
int g_queueHead = 0, g_queueCount = 0;
bool g_stop = false;
Thread g_thread;
bool g_threaded = false;

// Estadísticas (bajo g_lock)
u64 g_reads = 0, g_hits = 0, g_waits = 0, g_syncLoads = 0, g_prefetches = 0, g_waitTicks = 0, g_lastStats = 0;

int findChunk(s64 index)
{
	for (int i = 0; i < kChunks; ++i)
		if (g_chunk[i].state != kEmpty && g_chunk[i].index == index)
			return i;
	return -1;
}

// Bloque a reutilizar: uno vacío, o el listo usado hace más tiempo. Nunca uno que se está cargando.
int pickVictim()
{
	int best = -1;
	for (int i = 0; i < kChunks; ++i)
	{
		if (g_chunk[i].state == kEmpty)
			return i;
		if (g_chunk[i].state == kReady && (best < 0 || g_chunk[i].lastUse < g_chunk[best].lastUse))
			best = i;
	}
	return best;
}

// Lee el bloque `index` en g_data[slot]. Sin g_lock.
bool loadChunk(int slot, s64 index, u32 *bytesOut)
{
	const s64 offset = index * s64(kChunkBytes);
	if (offset >= g_fileSize)
		return false;
	const u64 want = u64(g_fileSize - offset < s64(kChunkBytes) ? g_fileSize - offset : s64(kChunkBytes));
	u64 got = 0;
	const Result rc = fsFileRead(&g_file, offset, g_data[slot], want, FsReadOption_None, &got);
	if (R_FAILED(rc) || got == 0)
	{
		std::fprintf(stderr, "[nx:disco] error de lectura en el bloque %ld (0x%X)\n", (long)index, rc);
		return false;
	}
	*bytesOut = u32(got);
	return true;
}

void requestAhead(s64 index)
{
	// Con g_lock tomado.
	const s64 lastChunk = (g_fileSize - 1) / s64(kChunkBytes);
	for (int k = 1; k <= kAhead; ++k)
	{
		const s64 want = index + k;
		if (want > lastChunk || findChunk(want) >= 0)
			continue;
		bool queued = false;
		for (int q = 0; q < g_queueCount; ++q)
			if (g_queue[(g_queueHead + q) % kQueue] == want)
				queued = true;
		if (queued || g_queueCount == kQueue)
			continue;
		g_queue[(g_queueHead + g_queueCount) % kQueue] = want;
		++g_queueCount;
	}
	if (g_queueCount)
		condvarWakeOne(&g_work);
}

void ioThread(void *)
{
	nxThreadPinSelf("NxIo");
	mutexLock(&g_lock);
	while (!g_stop)
	{
		if (!g_queueCount)
		{
			condvarWait(&g_work, &g_lock);
			continue;
		}
		const s64 index = g_queue[g_queueHead];
		g_queueHead = (g_queueHead + 1) % kQueue;
		--g_queueCount;
		if (findChunk(index) >= 0)
			continue;
		const int slot = pickVictim();
		if (slot < 0)
			continue;
		g_chunk[slot] = Chunk{index, 0, kLoading, ++g_clock};
		mutexUnlock(&g_lock);
		u32 bytes = 0;
		const bool ok = loadChunk(slot, index, &bytes);
		mutexLock(&g_lock);
		g_chunk[slot].state = ok ? kReady : kEmpty;
		g_chunk[slot].bytes = bytes;
		if (ok)
			++g_prefetches;
		condvarWakeAll(&g_changed);
	}
	mutexUnlock(&g_lock);
}

void logStats()
{
	// Con g_lock tomado. Cada 15 s si hubo lecturas.
	const u64 now = armGetSystemTick();
	if (!g_reads || armTicksToNs(now - g_lastStats) < 15000000000ull)
		return;
	g_lastStats = now;
	std::fprintf(stderr, "[nx:disco] %lu sectores, %.1f%% ya en memoria, %lu esperas a NxIo (%.1f ms), %lu lecturas directas, %lu bloques anticipados\n",
	             (unsigned long)g_reads, 100.0 * double(g_hits) / double(g_reads), (unsigned long)g_waits, double(armTicksToNs(g_waitTicks)) / 1e6,
	             (unsigned long)g_syncLoads, (unsigned long)g_prefetches);
	g_reads = g_hits = g_waits = g_syncLoads = g_prefetches = g_waitTicks = 0;
}

} // namespace

extern "C" int nxDiscOpen(const char *path)
{
	nxDiscClose();
	// Ruta de fs: sin "sdmc:"; relativa a la carpeta del juego si no empieza por '/'.
	char fsPath[FS_MAX_PATH];
	const char *p = path;
	if (std::strncmp(p, "sdmc:", 5) == 0)
		p += 5;
	if (p[0] == '/')
		std::snprintf(fsPath, sizeof(fsPath), "%s", p);
	else
		std::snprintf(fsPath, sizeof(fsPath), "%s/%s", CTR_NX_ROOT + 5, p);

	FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
	Result rc = fs ? fsFsOpenFile(fs, fsPath, FsOpenMode_Read, &g_file) : MAKERESULT(Module_Libnx, LibnxError_NotFound);
	if (R_SUCCEEDED(rc))
		rc = fsFileGetSize(&g_file, &g_fileSize);
	if (R_FAILED(rc))
	{
		std::fprintf(stderr, "[nx:disco] no se pudo abrir %s (0x%X): se usa stdio\n", fsPath, rc);
		return 0;
	}
	std::memset(g_chunk, 0, sizeof(g_chunk));
	g_queueHead = g_queueCount = 0;
	g_stop = false;
	g_open = true;
	if (R_SUCCEEDED(threadCreate(&g_thread, ioThread, nullptr, nullptr, 0x8000, 0x2B, -2)))
	{
		if (R_SUCCEEDED(threadStart(&g_thread)))
			g_threaded = true;
		else
			threadClose(&g_thread);
	}
	std::fprintf(stderr, "[nx:disco] %s: %ld sectores, lectura nativa por bloques de %u KB, caché %u KB, NxIo %s\n", fsPath,
	             (long)(g_fileSize / kSector), kChunkBytes / 1024, unsigned(sizeof(g_data) / 1024), g_threaded ? "activo" : "NO disponible");
	return 1;
}

extern "C" int nxDiscReady(void) { return g_open ? 1 : 0; }

extern "C" int nxDiscReadRaw(unsigned lba, void *sector)
{
	if (!g_open)
		return 0;
	const s64 index = s64(lba) / kChunkSectors;
	const u32 within = (lba % kChunkSectors) * kSector;
	mutexLock(&g_lock);
	++g_reads;
	bool first = true;
	for (;;)
	{
		const int slot = findChunk(index);
		if (slot >= 0 && g_chunk[slot].state == kReady)
		{
			const bool ok = within + kSector <= g_chunk[slot].bytes;
			if (ok)
				std::memcpy(sector, g_data[slot] + within, kSector);
			g_chunk[slot].lastUse = ++g_clock;
			if (first)
				++g_hits;
			if (g_threaded)
				requestAhead(index);
			logStats();
			mutexUnlock(&g_lock);
			return ok ? 1 : 0;
		}
		first = false;
		if (slot >= 0) // NxIo lo está trayendo: se espera a que acabe
		{
			const u64 t0 = armGetSystemTick();
			++g_waits;
			condvarWait(&g_changed, &g_lock);
			g_waitTicks += armGetSystemTick() - t0;
			continue;
		}
		const int victim = pickVictim();
		if (victim < 0) // todos cargándose (no debería pasar): esperar a uno
		{
			condvarWait(&g_changed, &g_lock);
			continue;
		}
		g_chunk[victim] = Chunk{index, 0, kLoading, ++g_clock};
		++g_syncLoads;
		mutexUnlock(&g_lock);
		u32 bytes = 0;
		const bool ok = loadChunk(victim, index, &bytes);
		mutexLock(&g_lock);
		g_chunk[victim].state = ok ? kReady : kEmpty;
		g_chunk[victim].bytes = bytes;
		condvarWakeAll(&g_changed);
		if (!ok)
		{
			mutexUnlock(&g_lock);
			return 0;
		}
	}
}

extern "C" void nxDiscClose(void)
{
	if (!g_open)
		return;
	if (g_threaded)
	{
		mutexLock(&g_lock);
		g_stop = true;
		condvarWakeAll(&g_work);
		mutexUnlock(&g_lock);
		threadWaitForExit(&g_thread);
		threadClose(&g_thread);
		g_threaded = false;
	}
	fsFileClose(&g_file);
	g_open = false;
}
