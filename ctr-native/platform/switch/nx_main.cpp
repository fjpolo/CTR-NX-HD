// CTR-NX: punto de entrada en la Switch.
//
// Carpeta en la SD (sdmc:/switch/ctr-nx):
//   ctr-nx.nro        el programa (hbmenu lista <carpeta>/<carpeta>.nro)
//   assets/ctr-u.bin  el disco del jugador (BIN MODE2/2352 de una pista, NTSC-U SCUS-94426)
//   env.txt           líneas CLAVE=VALOR opcionales (CTR_NX_SCALE=1..4, CTR_NX_FILTER=0/1, CTR_NX_TEXFILTER=0/1)
//   runtime.log       stdout + stderr de la última ejecución (runtime-prev.log la anterior)
//
// El juego corre en el hilo principal, fijado al núcleo 1, sobre una pila ESTÁTICA (en .bss): ctr-native guarda
// direcciones de variables de la pila en campos Ptr32 (4 bytes, relativos a la imagen del NRO), así que la pila tiene
// que estar dentro de la imagen. Ver include/ctr_ptr32.h y docs/PLAN.md.
#include "nx_update.h"
#include "nx_online.h"
#include <switch.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nx_display.h"
#include "nx_threads.h"

#ifndef CTR_NX_ROOT
#define CTR_NX_ROOT "sdmc:/switch/ctr-nx"
#endif
#ifndef CTR_NX_VERSION
#define CTR_NX_VERSION "0.1.0"
#endif

extern "C" int CTR_NxNativeMain(int argc, char *argv[]); // main.c (main de ctr-native, renombrado en Switch)
extern "C" char _start[]; // inicio real de la imagen (no __start__: es absoluto y vale 0)
extern "C" void nxNullReportNew(void);  // página nula al estilo PS1 (más abajo)
extern "C" void nxNullPageSummary(void);

namespace {

void loadEnvFile(const char *path)
{
	FILE *f = std::fopen(path, "r");
	if (!f)
		return;
	char line[512];
	while (std::fgets(line, sizeof(line), f))
	{
		char *end = line + std::strlen(line);
		while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' '))
			*--end = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;
		char *eq = std::strchr(line, '=');
		if (!eq)
			continue;
		*eq = '\0';
		setenv(line, eq + 1, 1);
		std::fprintf(stderr, "[nx] env.txt: %s=%s\n", line, eq + 1);
	}
	std::fclose(f);
}

// ---------------------------------------------------------------- registro
// stdout y stderr van a runtime.log por UN descriptor. El texto va a memoria y el hilo NxLog (núcleo 2) lo escribe:
// una escritura en la SD tarda milisegundos y no debe frenar al juego.
int g_logFd = -1;
Mutex g_logLock;
Mutex g_logFileLock;
CondVar g_logWake;
constexpr size_t kLogCapacity = 256 * 1024;
char g_logBuffers[2][kLogCapacity];
int g_logActive = 0;
size_t g_logUsed = 0, g_logDropped = 0;
bool g_logStop = false, g_logThreaded = false;
Thread g_logThread;

void logDrain()
{
	mutexLock(&g_logFileLock);
	mutexLock(&g_logLock);
	const char *data = g_logBuffers[g_logActive];
	size_t size = g_logUsed;
	const size_t dropped = g_logDropped;
	g_logActive ^= 1;
	g_logUsed = 0;
	g_logDropped = 0;
	mutexUnlock(&g_logLock);
	while (size && g_logFd >= 0)
	{
		const ssize_t n = write(g_logFd, data, size);
		if (n <= 0)
			break;
		data += n;
		size -= size_t(n);
	}
	if (dropped && g_logFd >= 0)
	{
		char line[64];
		const int n = std::snprintf(line, sizeof(line), "\n[nx:log] %zu bytes perdidos\n", dropped);
		if (n > 0)
			(void)write(g_logFd, line, size_t(n));
	}
	if (g_logFd >= 0)
		fsync(g_logFd); // confirma en la SD: si la consola se cuelga y hay que reiniciarla, el log ya está escrito
	mutexUnlock(&g_logFileLock);
}

void logThreadMain(void *)
{
	nxThreadPinSelf("NxLog");
	for (;;)
	{
		mutexLock(&g_logLock);
		if (!g_logStop)
			condvarWaitTimeout(&g_logWake, &g_logLock, 500000000ull);
		const bool stop = g_logStop;
		const bool pending = g_logUsed != 0;
		mutexUnlock(&g_logLock);
		if (pending)
			logDrain();
		if (stop)
			return;
	}
}

ssize_t logWrite(struct _reent *, void *, const char *ptr, size_t len)
{
	mutexLock(&g_logLock);
	const size_t n = len <= kLogCapacity - g_logUsed ? len : 0;
	if (n)
	{
		std::memcpy(g_logBuffers[g_logActive] + g_logUsed, ptr, n);
		g_logUsed += n;
	}
	else
	{
		g_logDropped += len;
	}
	const bool wake = g_logUsed > kLogCapacity / 2;
	mutexUnlock(&g_logLock);
	if (wake && g_logThreaded)
		condvarWakeOne(&g_logWake);
	return ssize_t(len);
}

devoptab_t g_logDevoptab;

void openLog()
{
	std::remove(CTR_NX_ROOT "/runtime-prev.log");
	std::rename(CTR_NX_ROOT "/runtime.log", CTR_NX_ROOT "/runtime-prev.log");
	g_logFd = open(CTR_NX_ROOT "/runtime.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
	std::memset(&g_logDevoptab, 0, sizeof(g_logDevoptab));
	g_logDevoptab.name = "ctrlog";
	g_logDevoptab.write_r = logWrite;
	devoptab_list[STD_OUT] = &g_logDevoptab;
	devoptab_list[STD_ERR] = &g_logDevoptab;
	setvbuf(stdout, nullptr, _IOLBF, 1024);
	setvbuf(stderr, nullptr, _IONBF, 0);
	if (R_SUCCEEDED(threadCreate(&g_logThread, logThreadMain, nullptr, nullptr, 0x8000, 0x3B, -2)))
	{
		if (R_SUCCEEDED(threadStart(&g_logThread)))
			g_logThreaded = true;
		else
			threadClose(&g_logThread);
	}
}

void closeLog()
{
	std::fflush(nullptr);
	if (g_logThreaded)
	{
		mutexLock(&g_logLock);
		g_logStop = true;
		mutexUnlock(&g_logLock);
		condvarWakeAll(&g_logWake);
		threadWaitForExit(&g_logThread);
		threadClose(&g_logThread);
		g_logThreaded = false;
	}
	logDrain();
	if (g_logFd >= 0)
	{
		close(g_logFd);
		g_logFd = -1;
	}
	fsdevCommitDevice("sdmc");
}

void crashWrite(const char *text, size_t size)
{
	while (size && g_logFd >= 0)
	{
		const ssize_t n = write(g_logFd, text, size);
		if (n <= 0)
			break;
		text += n;
		size -= size_t(n);
	}
}

// ---------------------------------------------------------------- E/S de la SD por búfer intermedio
// Ninguna lectura de la SD con el búfer de destino dentro de la memoria del juego: durante la llamada IPC el kernel
// bloquea esas páginas (lección de REO: Data Abort en otros hilos). Todo pasa por un búfer propio.
const devoptab_t *g_sdmcDirect = nullptr;
devoptab_t g_sdmcBounced;
constexpr size_t kBounceBytes = 256 * 1024;
Mutex g_bounceLock;
alignas(0x1000) uint8_t g_bounce[2][kBounceBytes];
bool g_bounceBusy[2];

uint8_t *takeBounce(int *slot)
{
	mutexLock(&g_bounceLock);
	for (int i = 0; i < 2; ++i)
	{
		if (!g_bounceBusy[i])
		{
			g_bounceBusy[i] = true;
			mutexUnlock(&g_bounceLock);
			*slot = i;
			return g_bounce[i];
		}
	}
	mutexUnlock(&g_bounceLock);
	*slot = -1;
	return nullptr;
}

void giveBounce(int slot)
{
	if (slot < 0)
		return;
	mutexLock(&g_bounceLock);
	g_bounceBusy[slot] = false;
	mutexUnlock(&g_bounceLock);
}

ssize_t bouncedRead(struct _reent *r, void *fd, char *ptr, size_t len)
{
	int slot;
	uint8_t *b = len ? takeBounce(&slot) : nullptr;
	if (!b)
		return g_sdmcDirect->read_r(r, fd, ptr, len);
	size_t done = 0;
	ssize_t result = 0;
	while (done < len)
	{
		const size_t n = len - done < kBounceBytes ? len - done : kBounceBytes;
		const ssize_t got = g_sdmcDirect->read_r(r, fd, reinterpret_cast<char *>(b), n);
		if (got < 0)
		{
			result = got;
			break;
		}
		std::memcpy(ptr + done, b, size_t(got));
		done += size_t(got);
		if (size_t(got) < n)
			break;
	}
	giveBounce(slot);
	return done || result >= 0 ? ssize_t(done) : result;
}

ssize_t bouncedWrite(struct _reent *r, void *fd, const char *ptr, size_t len)
{
	int slot;
	uint8_t *b = len ? takeBounce(&slot) : nullptr;
	if (!b)
		return g_sdmcDirect->write_r(r, fd, ptr, len);
	size_t done = 0;
	ssize_t result = 0;
	while (done < len)
	{
		const size_t n = len - done < kBounceBytes ? len - done : kBounceBytes;
		std::memcpy(b, ptr + done, n);
		const ssize_t put = g_sdmcDirect->write_r(r, fd, reinterpret_cast<const char *>(b), n);
		if (put < 0)
		{
			result = put;
			break;
		}
		done += size_t(put);
		if (size_t(put) < n)
			break;
	}
	giveBounce(slot);
	return done || result >= 0 ? ssize_t(done) : result;
}

void bounceSdmc()
{
	const int dev = FindDevice("sdmc:");
	if (dev < 0 || !devoptab_list[dev] || !devoptab_list[dev]->read_r || !devoptab_list[dev]->write_r)
		return;
	g_sdmcDirect = devoptab_list[dev];
	g_sdmcBounced = *g_sdmcDirect;
	g_sdmcBounced.read_r = bouncedRead;
	g_sdmcBounced.write_r = bouncedWrite;
	devoptab_list[dev] = &g_sdmcBounced;
}

AppletHookCookie g_appletCookie;
void appletEvent(AppletHookType hook, void *)
{
	static const char *const names[] = {"foco", "modo", "rendimiento", "petición de salida", "reanudar", "captura"};
	const unsigned n = unsigned(hook);
	std::fprintf(stderr, "[nx:applet] %s: foco=%d dock=%d\n", n < 6 ? names[n] : "?", int(appletGetFocusState()),
	             int(appletGetOperationMode() == AppletOperationMode_Console));
}

// ---------------------------------------------------------------- pila estática del juego
// 32 MB en .bss, dentro de la ventana de los Ptr32.
constexpr size_t kGameStackBytes = 32u << 20;
alignas(0x1000) uint8_t g_gameStack[kGameStackBytes];

struct GameArgs
{
	int argc;
	char **argv;
	int result;
};

// ---------------------------------------------------------------- vigilante (NxWatch, núcleo 2)
// El juego llama a nxHeartbeat en cada VBlank. Si deja de hacerlo, NxWatch pausa un instante el hilo del juego, lee
// su PC/LR y recorre su pila por los punteros de marco (-fno-omit-frame-pointer), lo reanuda y lo anota. Así un
// cuelgue deja en runtime.log la función exacta (buscar los +offsets en ctr-nx.sym).
std::atomic<u32> g_heartbeat{0};
const char *volatile g_phase = "inicio";
std::atomic<bool> g_watchStop{false};
Thread g_watchThread;
bool g_watchThreaded = false;

struct Sample
{
	Result rc;
	u64 pc, lr, sp;
	int frames;
	u64 frame[14];
};

uintptr_t imageRel(u64 a)
{
	const uintptr_t base = (uintptr_t)_start;
	return a >= base && a < base + 0x4000000 ? uintptr_t(a - base) : 0;
}

void sampleGame(Handle h, uintptr_t stackLo, uintptr_t stackHi, Sample &out)
{
	out = Sample{};
	out.rc = svcSetThreadActivity(h, ThreadActivity_Paused);
	if (R_FAILED(out.rc))
		return;
	ThreadContext ctx;
	Result rc = 0;
	for (int tries = 0; tries < 20; ++tries) // la pausa tarda un instante en aplicarse si el hilo corre en otro núcleo
	{
		rc = svcGetThreadContext3(&ctx, h);
		if (R_SUCCEEDED(rc))
			break;
		svcSleepThread(1000000ull);
	}
	out.rc = rc;
	if (R_SUCCEEDED(rc))
	{
		out.pc = ctx.pc.x;
		out.lr = ctx.lr;
		out.sp = ctx.sp;
		uintptr_t fp = ctx.fp;
		while (out.frames < 14 && fp >= stackLo && fp + 16 <= stackHi && (fp & 7) == 0)
		{
			const u64 *rec = (const u64 *)fp;
			out.frame[out.frames++] = rec[1];
			if (rec[0] <= fp)
				break;
			fp = uintptr_t(rec[0]);
		}
	}
	svcSetThreadActivity(h, ThreadActivity_Runnable);
	// Nada de printf con el hilo pausado: podría tener tomado el cerrojo del registro.
}

// Portátil: GPU a 460,8 MHz con la CPU de serie (1020 MHz) y la RAM a 1600 MHz, como REO-NX y los otros ports
// (configuración de rendimiento estándar 0x92220008, no es overclock). En la base la GPU ya va a 768 MHz.
void setPerformance()
{
	if (R_FAILED(apmInitialize()))
	{
		std::fprintf(stderr, "[nx] apm no disponible: relojes de serie\n");
		return;
	}
	const Result rc = apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, 0x92220008);
	u32 current = 0;
	apmGetPerformanceConfiguration(ApmPerformanceMode_Normal, &current);
	apmExit();
	unsigned gpuMhz = 0;
	if (R_SUCCEEDED(clkrstInitialize()))
	{
		ClkrstSession ses;
		u32 hz = 0;
		if (R_SUCCEEDED(clkrstOpenSession(&ses, PcvModuleId_GPU, 3)))
		{
			clkrstGetClockRate(&ses, &hz);
			clkrstCloseSession(&ses);
		}
		clkrstExit();
		gpuMhz = hz / 1000000u;
	}
	std::fprintf(stderr, "[nx] rendimiento en portátil: rc 0x%x, configuración 0x%08x (GPU 460 MHz); GPU ahora %u MHz\n", rc, current,
	             gpuMhz);
}

void watchReport(double seconds, uintptr_t stackLo, uintptr_t stackHi)
{
	const u32 beats = g_heartbeat.load(std::memory_order_relaxed);
	std::fprintf(stderr, "[nx:vigía] el juego lleva %.1f s sin VBlank (fase: %s, VBlanks totales %u)%s\n", seconds, g_phase, beats,
	             beats ? "" : " - aún no había empezado a contar VBlanks");
	const Handle h = (Handle)nxThreadHandle("CtrGame");
	if (h == INVALID_HANDLE)
		return;
	for (int i = 0; i < 3; ++i)
	{
		Sample smp;
		sampleGame(h, stackLo, stackHi, smp);
		if (R_FAILED(smp.rc))
		{
			std::fprintf(stderr, "[nx:vigía] no se pudo leer el hilo del juego (0x%X)\n", smp.rc);
			return;
		}
		char line[640];
		int n = std::snprintf(line, sizeof line, "[nx:vigía] muestra %d: PC +0x%lx LR +0x%lx SP 0x%lx pila:", i, (unsigned long)imageRel(smp.pc),
		                      (unsigned long)imageRel(smp.lr), (unsigned long)smp.sp);
		for (int f = 0; f < smp.frames && n > 0 && n < int(sizeof line) - 24; ++f)
			n += std::snprintf(line + n, sizeof line - size_t(n), " +0x%lx", (unsigned long)imageRel(smp.frame[f]));
		std::fprintf(stderr, "%s\n", line);
		svcSleepThread(40000000ull);
	}
	std::fprintf(stderr, "[nx:vigía] busca los +0x en ctr-nx.sym (nm -n): la función es la de dirección inmediatamente menor\n");
	logDrain();
}

void watchThreadMain(void *arg)
{
	nxThreadPinSelf("NxWatch");
	const uintptr_t *range = (const uintptr_t *)arg;
	const uintptr_t stackLo = range[0], stackHi = range[1];
	u32 last = g_heartbeat.load();
	u64 lastChange = armGetSystemTick();
	int reports = 0;
	while (!g_watchStop.load())
	{
		svcSleepThread(500000000ull);
		nxNullReportNew();
		const u32 beat = g_heartbeat.load(std::memory_order_relaxed);
		const u64 now = armGetSystemTick();
		if (beat != last)
		{
			if (reports)
				std::fprintf(stderr, "[nx:vigía] el juego vuelve a avanzar\n");
			last = beat;
			lastChange = now;
			reports = 0;
			continue;
		}
		const double stalled = double(armTicksToNs(now - lastChange)) / 1e9;
		// Aviso a los 4 s y luego cada vez más espaciado (las cargas largas también paran el VBlank un rato).
		if (reports < 6 && stalled >= 4.0 * double(1 << reports))
		{
			++reports;
			watchReport(stalled, stackLo, stackHi);
		}
	}
}

void gameEntry(void *p)
{
	GameArgs *a = (GameArgs *)p;
	try
	{
		a->result = CTR_NxNativeMain(a->argc, a->argv);
	}
	catch (const std::exception &e)
	{
		std::fprintf(stderr, "[nx] el juego se detuvo: %s\n", e.what());
		a->result = 1;
	}
	catch (...)
	{
		std::fprintf(stderr, "[nx] el juego se detuvo: excepción desconocida\n");
		a->result = 1;
	}
}

} // namespace

// Cambia la pila (x2) y llama a fn(arg); al volver, restaura la pila original.
extern "C" void nxRunOnStack(void (*fn)(void *), void *arg, void *stackTop);
asm(R"(
    .section .text.nxRunOnStack, "ax", %progbits
    .global nxRunOnStack
    .type nxRunOnStack, %function
    .align 2
nxRunOnStack:
    stp x29, x30, [sp, #-32]!
    str x19, [sp, #16]
    mov x29, sp
    mov x19, sp
    mov sp, x2
    mov x16, x0
    mov x0, x1
    blr x16
    mov sp, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
    .size nxRunOnStack, .-nxRunOnStack
)");

extern "C" void nxLogFlush(void) { logDrain(); }

extern "C" void nxPhase(const char *name)
{
	g_phase = name;
	std::fprintf(stderr, "[nx:fase] %s (%.3f s)\n", name, double(armTicksToNs(armGetSystemTick())) / 1e9);
	logDrain();
}

extern "C" void nxHeartbeat(void) { g_heartbeat.fetch_add(1, std::memory_order_relaxed); }

extern "C" void nxFatal(const char *what)
{
	std::fprintf(stderr, "\n[nx] ERROR FATAL: %s (fase: %s)\n", what, g_phase);
	closeLog();
	diagAbortWithResult(MAKERESULT(Module_HomebrewLoader, 0xC8));
	__builtin_unreachable();
}

// Un Ptr32 que no cabe en la ventana de 4 GiB sobre la imagen: se para con el aviso en runtime.log.
extern "C" void CtrPtr32_OutOfWindow(uintptr_t address, const char *what)
{
	const uintptr_t base = (((uintptr_t)_start) & ~(uintptr_t)0xFFFFF) - 0x100000;
	std::fprintf(stderr, "\n[nx] PUNTERO FUERA DE LA VENTANA Ptr32 (%s): 0x%lx, base 0x%lx, desde +0x%lx\n", what, (unsigned long)address,
	             (unsigned long)base, (unsigned long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)_start));
	closeLog();
	diagAbortWithResult(MAKERESULT(Module_HomebrewLoader, 0xC7));
	__builtin_unreachable();
}

// ---------------------------------------------------------------------------------------------------------------
// Página nula al estilo PS1. En la PS1 la RAM baja (0x0-0xFFFF) es memoria del sistema: un juego que lee o escribe a
// través de un puntero NULL (p. ej. NULL->campo) no se cae, y CTR lo hace en varios sitios que en PS1 pasan sin que
// nadie lo note. En la Switch esa página no existe y es una excepción que cuelga la consola. Aquí se emula la PS1:
//   - escritura en < 64 KB: se ignora;
//   - lectura en < 64 KB: el registro destino recibe 0 (también los de coma flotante/SIMD y los pares LDP);
//   - salto a < 64 KB (puntero a función NULL): vuelve a LR con x0 = 0;
// y el juego sigue en la instrucción siguiente. Cada sitio distinto se anota en runtime.log ([nx:nulo]) para
// corregirlo en el código. Todo lo demás sigue el camino de siempre (__libnx_exception_handler y cuelgue).
//
// Se sustituye __libnx_exception_entry (débil en libnx): el núcleo entra con x0 = tipo y x1 = marco
// ThreadExceptionFrameA64 (x0-x8, lr, sp, pc, pstate... que restaura en svcReturnFromException(0)); x9-x29 y q0-q31
// siguen vivos en los registros, así que se guardan antes de llamar a C y se reponen después.
namespace {
constexpr u64 kNullPage = 0x10000;
struct NullSite
{
	std::atomic<u64> pc;
	u64 far;
	std::atomic<u32> count;
	u32 kind; // 0 lectura, 1 escritura, 2 salto
};
constexpr int kNullSites = 64;
NullSite g_nullSites[kNullSites];
std::atomic<u32> g_nullSiteCount{0};
std::atomic<u64> g_nullTotal{0};
int g_nullReported = 0;
} // namespace

extern "C" {
alignas(16) u8 g_nxNullStack[0x4000];
alignas(16) u64 g_nxNullSave[(0xC0 + 32 * 16) / 8]; // x9..x29 (0x00), sp (0xB0), q0..q31 (0xC0)
alignas(16) u32 g_nxNullLock = 0;

static inline u64 nullGetX(ThreadExceptionFrameA64 *f, u64 *save, u32 n)
{
	if (n <= 8)
		return f->cpu_gprs[n];
	if (n <= 29)
		return save[n - 9];
	if (n == 30)
		return f->lr;
	return f->sp; // 31 como base = sp
}

static inline void nullSetX(ThreadExceptionFrameA64 *f, u64 *save, u32 n, u64 v)
{
	if (n <= 8)
		f->cpu_gprs[n] = v;
	else if (n <= 29)
		save[n - 9] = v;
	else if (n == 30)
		f->lr = v;
	// 31 como destino = xzr: nada
}

static inline void nullZeroDest(ThreadExceptionFrameA64 *f, u64 *save, u32 rt, bool simd)
{
	if (simd)
	{
		save[0xC0 / 8 + rt * 2] = 0;
		save[0xC0 / 8 + rt * 2 + 1] = 0;
	}
	else
		nullSetX(f, save, rt, 0);
}

static inline void nullWriteback(ThreadExceptionFrameA64 *f, u64 *save, u32 rn, s64 imm)
{
	if (rn == 31)
		f->sp += u64(imm);
	else
		nullSetX(f, save, rn, nullGetX(f, save, rn) + u64(imm));
}

static inline s64 nullSext(u32 v, int bits) { return s64(s32(v << (32 - bits)) >> (32 - bits)); }

// Carga/almacenamiento de un registro o de un par (las formas que genera el compilador para p->campo). Atómicas,
// exclusivas y LD1/ST1 de estructuras no: esas siguen el camino normal.
static bool nullEmulate(u32 in, ThreadExceptionFrameA64 *f, u64 *save, u32 &kind)
{
	const bool simd = (in >> 26) & 1;
	const u32 rt = in & 31, rn = (in >> 5) & 31;
	if ((in & 0x3A000000) == 0x28000000) // LDP/STP (y LDNP/STNP, LDPSW)
	{
		const u32 opc = in >> 30, mode = (in >> 23) & 3, rt2 = (in >> 10) & 31;
		const bool load = (in >> 22) & 1;
		if (opc == 3 || (!simd && opc == 1 && !load))
			return false;
		const int scale = simd ? int(2 + opc) : int(2 + (opc >> 1));
		const s64 imm = nullSext((in >> 15) & 0x7F, 7) * (s64(1) << scale);
		if (load)
		{
			nullZeroDest(f, save, rt, simd);
			nullZeroDest(f, save, rt2, simd);
		}
		if (mode == 1 || mode == 3)
			nullWriteback(f, save, rn, imm);
		kind = load ? 0 : 1;
		return true;
	}
	bool writeback = false;
	s64 imm = 0;
	if ((in & 0x3B000000) == 0x39000000)
	{ // inmediato sin signo
	}
	else if ((in & 0x3B200000) == 0x38000000)
	{ // inmediato de 9 bits: sin escalar, post-índice (01), pre-índice (11), sin privilegios (10)
		const u32 mode = (in >> 10) & 3;
		writeback = mode == 1 || mode == 3;
		imm = nullSext((in >> 12) & 0x1FF, 9);
	}
	else if ((in & 0x3B200C00) == 0x38200800)
	{ // desplazamiento en registro
	}
	else
		return false;
	const u32 size = in >> 30, opc = (in >> 22) & 3;
	bool load;
	if (simd)
		load = opc & 1;
	else
	{
		if (size == 3 && opc == 2)
		{ // PRFM: no hace nada
			kind = 0;
			return true;
		}
		if (opc == 3 && size >= 2)
			return false;
		load = opc != 0;
	}
	if (load)
		nullZeroDest(f, save, rt, simd);
	if (writeback)
		nullWriteback(f, save, rn, imm);
	kind = load ? 0 : 1;
	return true;
}

static void nullRecord(u64 pc, u64 far, u32 kind)
{
	g_nullTotal.fetch_add(1, std::memory_order_relaxed);
	const u32 n = g_nullSiteCount.load(std::memory_order_acquire);
	for (u32 i = 0; i < n && i < u32(kNullSites); ++i)
		if (g_nullSites[i].pc.load(std::memory_order_relaxed) == pc)
		{
			g_nullSites[i].count.fetch_add(1, std::memory_order_relaxed);
			return;
		}
	if (n >= u32(kNullSites))
		return;
	g_nullSites[n].far = far;
	g_nullSites[n].kind = kind;
	g_nullSites[n].count.store(1, std::memory_order_relaxed);
	g_nullSites[n].pc.store(pc, std::memory_order_relaxed);
	g_nullSiteCount.store(n + 1, std::memory_order_release); // un solo escritor a la vez (cerrojo de la entrada)
}

// Devuelve 1 si la excepción queda resuelta (marco y registros guardados ya modificados).
int nxNullPageFixup(u32 desc, ThreadExceptionFrameA64 *f, u64 *save)
{
	const u32 ec = f->esr >> 26;
	if (ec == 0x24 && (f->esr & 0x3C) == 0x04 && f->far < kNullPage) // abort de datos, fallo de traducción
	{
		u32 kind = 0;
		if (!nullEmulate(*(const u32 *)f->elr_el1, f, save, kind))
			return 0;
		nullRecord(f->elr_el1, f->far, kind);
		f->elr_el1 += 4;
		return 1;
	}
	if (ec == 0x20 && f->elr_el1 < kNullPage && f->lr >= kNullPage && (f->lr & 3) == 0) // salto a NULL
	{
		nullRecord(f->lr - 4, f->elr_el1, 2);
		f->cpu_gprs[0] = 0;
		f->elr_el1 = f->lr;
		return 1;
	}
	(void)desc;
	return 0;
}
} // extern "C"

asm(R"(
    .section .text.__libnx_exception_entry, "ax", %progbits
    .global __libnx_exception_entry
    .type __libnx_exception_entry, %function
    .align 2
__libnx_exception_entry:
    cbz x1, .Lnx_exc_abort
    // x0-x8 y x30 están en el marco (x1): se pueden usar. Cerrojo para la zona de guardado.
    adrp x2, g_nxNullLock
    add x2, x2, :lo12:g_nxNullLock
    mov w3, #1
1:  ldaxr w4, [x2]
    cbnz w4, .Lnx_exc_libnx
    stxr w5, w3, [x2]
    cbnz w5, 1b
    adrp x2, g_nxNullSave
    add x2, x2, :lo12:g_nxNullSave
    stp x9, x10, [x2, #0x00]
    stp x11, x12, [x2, #0x10]
    stp x13, x14, [x2, #0x20]
    stp x15, x16, [x2, #0x30]
    stp x17, x18, [x2, #0x40]
    stp x19, x20, [x2, #0x50]
    stp x21, x22, [x2, #0x60]
    stp x23, x24, [x2, #0x70]
    stp x25, x26, [x2, #0x80]
    stp x27, x28, [x2, #0x90]
    str x29, [x2, #0xA0]
    mov x3, sp
    str x3, [x2, #0xB0]
    add x4, x2, #0xC0
    stp q0, q1, [x4], #32
    stp q2, q3, [x4], #32
    stp q4, q5, [x4], #32
    stp q6, q7, [x4], #32
    stp q8, q9, [x4], #32
    stp q10, q11, [x4], #32
    stp q12, q13, [x4], #32
    stp q14, q15, [x4], #32
    stp q16, q17, [x4], #32
    stp q18, q19, [x4], #32
    stp q20, q21, [x4], #32
    stp q22, q23, [x4], #32
    stp q24, q25, [x4], #32
    stp q26, q27, [x4], #32
    stp q28, q29, [x4], #32
    stp q30, q31, [x4], #32
    adrp x3, g_nxNullStack + 0x4000
    add x3, x3, :lo12:g_nxNullStack + 0x4000
    mov sp, x3
    mov x19, x0
    mov x20, x1
    mov x21, x2
    mov x29, #0
    bl nxNullPageFixup
    mov w5, w0
    mov x0, x19
    mov x1, x20
    mov x2, x21
    ldr x3, [x2, #0xB0]
    mov sp, x3
    add x4, x2, #0xC0
    ldp q0, q1, [x4], #32
    ldp q2, q3, [x4], #32
    ldp q4, q5, [x4], #32
    ldp q6, q7, [x4], #32
    ldp q8, q9, [x4], #32
    ldp q10, q11, [x4], #32
    ldp q12, q13, [x4], #32
    ldp q14, q15, [x4], #32
    ldp q16, q17, [x4], #32
    ldp q18, q19, [x4], #32
    ldp q20, q21, [x4], #32
    ldp q22, q23, [x4], #32
    ldp q24, q25, [x4], #32
    ldp q26, q27, [x4], #32
    ldp q28, q29, [x4], #32
    ldp q30, q31, [x4], #32
    ldp x9, x10, [x2, #0x00]
    ldp x11, x12, [x2, #0x10]
    ldp x13, x14, [x2, #0x20]
    ldp x15, x16, [x2, #0x30]
    ldp x17, x18, [x2, #0x40]
    ldp x19, x20, [x2, #0x50]
    ldp x21, x22, [x2, #0x60]
    ldp x23, x24, [x2, #0x70]
    ldp x25, x26, [x2, #0x80]
    ldp x27, x28, [x2, #0x90]
    ldr x29, [x2, #0xA0]
    adrp x6, g_nxNullLock
    add x6, x6, :lo12:g_nxNullLock
    stlr wzr, [x6]
    cbz w5, .Lnx_exc_libnx
    // Resuelta: x0-x8 y lr del marco (el núcleo los repone igualmente) y svcReturnFromException(0).
    mov x0, x1
    ldp x1, x2, [x0, #0x08]
    ldp x3, x4, [x0, #0x18]
    ldp x5, x6, [x0, #0x28]
    ldp x7, x8, [x0, #0x38]
    ldr x30, [x0, #0x48]
    mov w0, wzr
    svc 0x28
    b .

    // ---- el camino de libnx (copia de nx/source/runtime/exception.s), sin cambios
.Lnx_exc_libnx:
    adrp x5, :got:__libnx_exception_handler
    ldr x5, [x5, #:got_lo12:__libnx_exception_handler]
    cmp x5, #0
    beq .Lnx_exc_abort
    stp x9, x10, [sp, #-16]!
    stp x11, x12, [sp, #-16]!
    stp x13, x14, [sp, #-16]!
    stp x15, x16, [sp, #-16]!
    stp x17, x18, [sp, #-16]!
    stp x19, x20, [sp, #-16]!
    str x21, [sp, #-16]!
    stp x0, x1, [sp, #-16]!
    sub sp, sp, #16
    mov x0, sp
    mov x1, #8
    mov w2, wzr
    mov x3, #0
    bl svcGetInfo
    mov w6, w0
    ldr x7, [sp], #16
    ldp x0, x1, [sp], #16
    ldr x21, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x17, x18, [sp], #16
    ldp x15, x16, [sp], #16
    ldp x13, x14, [sp], #16
    ldp x11, x12, [sp], #16
    ldp x9, x10, [sp], #16
    cbnz w6, .Lnx_exc_abort
    adrp x6, __nx_exception_ignoredebug
    ldr  w5, [x6, #:lo12:__nx_exception_ignoredebug]
    cbnz w5, .Lnx_exc_start
    cbnz x7, .Lnx_exc_abort
.Lnx_exc_start:
    adrp x2, __nx_exceptiondump
    add  x2, x2, #:lo12:__nx_exceptiondump
    mov x5, x2
    str w0, [x2], #4
    str wzr, [x2], #4
    str wzr, [x2], #4
    str wzr, [x2], #4
    ldp x3, x4, [x1]
    str x5, [x1], #16
    stp x3, x4, [x2], #16
    ldp x3, x4, [x1], #16
    stp x3, x4, [x2], #16
    ldp x3, x4, [x1], #16
    stp x3, x4, [x2], #16
    ldp x3, x4, [x1], #16
    stp x3, x4, [x2], #16
    ldr x3, [x1], #8
    str x3, [x2], #8
    str x9, [x2], #8
    stp x10, x11, [x2], #16
    stp x12, x13, [x2], #16
    stp x14, x15, [x2], #16
    stp x16, x17, [x2], #16
    stp x18, x19, [x2], #16
    stp x20, x21, [x2], #16
    stp x22, x23, [x2], #16
    stp x24, x25, [x2], #16
    stp x26, x27, [x2], #16
    str x28, [x2], #8
    str x29, [x2], #8
    ldr x3, [x1], #8
    str x3, [x2], #8
    adrp x4, __nx_exception_stack
    add  x4, x4, #:lo12:__nx_exception_stack
    adrp x5, __nx_exception_stack_size
    ldr  x5, [x5, #:lo12:__nx_exception_stack_size]
    add x4, x4, x5
    ldr x3, [x1]
    str x4, [x1], #8
    str x3, [x2], #8
    adrp x4, nxExceptionReturnEntry
    add  x4, x4, #:lo12:nxExceptionReturnEntry
    ldr x3, [x1]
    str x4, [x1], #8
    str x3, [x2], #8
    str xzr, [x2], #8
    stp q0, q1, [x2], #32
    stp q2, q3, [x2], #32
    stp q4, q5, [x2], #32
    stp q6, q7, [x2], #32
    stp q8, q9, [x2], #32
    stp q10, q11, [x2], #32
    stp q12, q13, [x2], #32
    stp q14, q15, [x2], #32
    stp q16, q17, [x2], #32
    stp q18, q19, [x2], #32
    stp q20, q21, [x2], #32
    stp q22, q23, [x2], #32
    stp q24, q25, [x2], #32
    stp q26, q27, [x2], #32
    stp q28, q29, [x2], #32
    stp q30, q31, [x2], #32
    ldr w3, [x1], #4
    str w3, [x2], #4
    ldr w3, [x1], #4
    str w3, [x2], #4
    ldr w3, [x1], #4
    str w3, [x2], #4
    ldr w3, [x1], #4
    str w3, [x2], #4
    ldr x3, [x1], #8
    str x3, [x2], #8
    mov w0, wzr
    b .Lnx_exc_end
.Lnx_exc_abort:
    mov w0, #0xf801
.Lnx_exc_end:
    bl svcReturnFromException
    b .
    .size __libnx_exception_entry, .-__libnx_exception_entry

    .section .text.nxExceptionReturnEntry, "ax", %progbits
    .global nxExceptionReturnEntry
    .type nxExceptionReturnEntry, %function
    .align 2
nxExceptionReturnEntry:
    bl __libnx_exception_handler
    mov w0, wzr
    mov x1, #0
    mov x2, #0
    bl svcBreak
    b .
    .size nxExceptionReturnEntry, .-nxExceptionReturnEntry
)");

// Los sitios nuevos de la página nula van al registro desde el vigía (no desde la excepción: printf usa cerrojos).
extern "C" void nxNullReportNew(void)
{
	const int n = int(g_nullSiteCount.load(std::memory_order_acquire));
	static const char *const kinds[] = {"lectura", "escritura", "salto"};
	const uintptr_t base = (uintptr_t)_start;
	for (; g_nullReported < n; ++g_nullReported)
	{
		const NullSite &s = g_nullSites[g_nullReported];
		const u64 pc = s.pc.load(std::memory_order_relaxed);
		std::fprintf(stderr, "[nx:nulo] %s en 0x%lx desde +0x%lx: ignorado como en la PS1 (busca +0x en ctr-nx.sym)\n",
		             kinds[s.kind < 3 ? s.kind : 0], (unsigned long)s.far, (unsigned long)(pc >= base ? pc - base : pc));
	}
}

extern "C" void nxNullPageSummary(void)
{
	nxNullReportNew();
	const u64 total = g_nullTotal.load(std::memory_order_relaxed);
	if (total)
		std::fprintf(stderr, "[nx:nulo] %lu accesos a la página nula en %d sitios\n", (unsigned long)total, g_nullReported);
}

extern "C" {
alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

// Excepción de CPU: lo que quedaba en memoria y dónde falló van a runtime.log (direcciones relativas a la imagen,
// como en ctr-nx.sym).
void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
	static volatile bool inside = false;
	if (!inside && g_logFd >= 0)
	{
		inside = true;
		crashWrite(g_logBuffers[g_logActive], g_logUsed < kLogCapacity ? g_logUsed : kLogCapacity);
		const uintptr_t base = (uintptr_t)_start;
		const auto rel = [base](u64 a) { return a >= base ? a - base : 0; };
		static char line[512];
		const int n = std::snprintf(line, sizeof line,
		                            "\n[nx] EXCEPCIÓN tipo 0x%x: PC=0x%lx (+0x%lx) LR=0x%lx (+0x%lx) SP=0x%lx FAR=0x%lx (+0x%lx) ESR=0x%x\n"
		                            "[nx] busca +PC y +LR en ctr-nx.sym\n",
		                            ctx->error_desc, (unsigned long)ctx->pc.x, (unsigned long)rel(ctx->pc.x), (unsigned long)ctx->lr.x,
		                            (unsigned long)rel(ctx->lr.x), (unsigned long)ctx->sp.x, (unsigned long)ctx->far.x,
		                            (unsigned long)rel(ctx->far.x), ctx->esr);
		if (n > 0)
			crashWrite(line, size_t(n) < sizeof line ? size_t(n) : sizeof line - 1);
		fsync(g_logFd);
	}
	svcReturnFromException(MAKERESULT(Module_Kernel, KernelError_UnhandledUserInterrupt));
}
}

int main(int argc, char **argv)
{
	bounceSdmc();
	mkdir(CTR_NX_ROOT, 0777);
	mkdir(CTR_NX_ROOT "/assets", 0777);
	chdir(CTR_NX_ROOT);
	openLog();
	atexit(closeLog); // el último en ejecutarse al salir (exit() desde el juego incluido)
	std::fprintf(stderr, "[nx] CTR-NX %s (Crash Team Racing, ctr-native) arrancando\n", CTR_NX_VERSION);
	const uintptr_t image = (uintptr_t)_start;
	std::fprintf(stderr, "[nx] imagen en 0x%lx, ventana Ptr32 desde 0x%lx; pila del juego 0x%lx-0x%lx\n", (unsigned long)image,
	             (unsigned long)((image & ~(uintptr_t)0xFFFFF) - 0x100000), (unsigned long)(uintptr_t)g_gameStack,
	             (unsigned long)((uintptr_t)g_gameStack + kGameStackBytes));
	appletHook(&g_appletCookie, appletEvent, nullptr);
	setPerformance();
	const AppletType type = appletGetAppletType();
	std::fprintf(stderr, "[nx] modo %s\n",
	             type == AppletType_Application || type == AppletType_SystemApplication ? "aplicación"
	                                                                                     : "APPLET (menos memoria: mejor lanzar hbmenu con R sobre un juego)");
	loadEnvFile(CTR_NX_ROOT "/env.txt");
	nxUpdateSetNroPath(argc > 0 ? argv[0] : nullptr); // la búsqueda empieza al cargar los ajustes (nxSettingsLoad)
	u64 allowedCores = 0;
	svcGetInfo(&allowedCores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
	std::fprintf(stderr, "[nx] núcleos permitidos 0x%lx\n", (unsigned long)allowedCores);

	nxThreadPinSelf("CtrGame");
	static uintptr_t stackRange[2] = {(uintptr_t)g_gameStack, (uintptr_t)g_gameStack + kGameStackBytes};
	if (R_SUCCEEDED(threadCreate(&g_watchThread, watchThreadMain, stackRange, nullptr, 0x8000, 0x3A, -2)))
	{
		if (R_SUCCEEDED(threadStart(&g_watchThread)))
			g_watchThreaded = true;
		else
			threadClose(&g_watchThread);
	}
	nxPhase("entrando en ctr-native");
	static char arg0[] = "ctr-nx";
	static char *defaultArgv[] = {arg0, nullptr};
	GameArgs args{1, defaultArgv, 1};
	(void)argc;
	(void)argv;
	nxRunOnStack(gameEntry, &args, g_gameStack + kGameStackBytes);
	std::fprintf(stderr, "[nx] fin (código %d)\n", args.result);
	nxNullPageSummary();
	nxo::shutdown();
	nxUpdateStop();
	if (g_watchThreaded)
	{
		g_watchStop.store(true);
		threadWaitForExit(&g_watchThread);
		threadClose(&g_watchThread);
	}
	return 0; // hbloader: un código distinto de 0 se toma como error
}
