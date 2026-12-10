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
	nxUpdateStop();
	if (g_watchThreaded)
	{
		g_watchStop.store(true);
		threadWaitForExit(&g_watchThread);
		threadClose(&g_watchThread);
	}
	return 0; // hbloader: un código distinto de 0 se toma como error
}
