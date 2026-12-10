// CTR-NX: banco de pruebas de PC (Linux x86_64) del modo CTR_NATIVE_LP64.
//
// Ejecuta el MISMO código del juego que la Switch (main.c como C++ con Ptr32) sobre el renderizador OpenGL de
// ctr-native (Mesa por software en Xvfb), para encontrar fallos de la conversión a 64 bits sin depender de la consola.
// Como en la Switch: base de los Ptr32 bajo la imagen del ejecutable (enlazado como PIE, por encima de 4 GiB), pila del juego estática dentro
// de la imagen y vigilante que detiene el proceso (SIGTRAP, para gdb) si el juego deja de contar VBlanks.
//
// Variables de entorno:
//   CTR_PC64_SECONDS  segundos hasta salir solo (por defecto 90)
//   CTR_PC64_STALL    segundos sin VBlank para considerar el juego colgado (por defecto 10)
//   CTR_PC64_KEYS     guion de teclas: "t:TECLA[:duración] ..." (t y duración en s; TECLA = nombre SDL: Return, C, X,
//                     Up, Down, Left, Right...), p. ej. "20:Return 22:C 24:C:0.3"
//   CTR_PC64_REPEAT   "TECLA:periodo:desde" pulsa TECLA cada periodo s desde el segundo indicado (p. ej. "C:1.5:20")
#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <ctime>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <vector>

extern "C" int CTR_NxNativeMain(int argc, char *argv[]);
extern "C" char __executable_start[];

extern "C" uintptr_t CtrPtr32_Base(void) { return (((uintptr_t)__executable_start) & ~(uintptr_t)0xFFFFF) - (uintptr_t)0x100000; }

extern "C" void CtrPtr32_OutOfWindow(uintptr_t address, const char *what)
{
	std::fprintf(stderr, "\n[pc64] PUNTERO FUERA DE LA VENTANA Ptr32 (%s): 0x%lx, base 0x%lx\n", what, (unsigned long)address,
	             (unsigned long)CtrPtr32_Base());
	void *frames[32];
	const int n = backtrace(frames, 32);
	backtrace_symbols_fd(frames, n, 2);
	std::fflush(nullptr);
	raise(SIGTRAP);
	std::abort();
}

namespace {

double nowSeconds()
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
}

double g_start = 0;
std::atomic<unsigned> g_heartbeat{0};
const char *volatile g_phase = "inicio";

// ---------------------------------------------------------------- teclado automático
bool g_keys[SDL_SCANCODE_COUNT];
struct KeyEvent
{
	double t, dur;
	SDL_Scancode code;
};
std::vector<KeyEvent> g_script;
SDL_Scancode g_repeatKey = SDL_SCANCODE_UNKNOWN;
double g_repeatPeriod = 0, g_repeatFrom = 0;

SDL_Scancode keyFromName(const char *name)
{
	const SDL_Scancode c = SDL_GetScancodeFromName(name);
	if (c == SDL_SCANCODE_UNKNOWN)
		std::fprintf(stderr, "[pc64] tecla desconocida: %s\n", name);
	return c;
}

void parseScript()
{
	if (const char *s = std::getenv("CTR_PC64_KEYS"))
	{
		char buf[4096];
		std::snprintf(buf, sizeof buf, "%s", s);
		for (char *tok = std::strtok(buf, " "); tok; tok = std::strtok(nullptr, " "))
		{
			char *a = std::strchr(tok, ':');
			if (!a)
				continue;
			*a++ = 0;
			char *b = std::strchr(a, ':');
			double dur = 0.15;
			if (b)
			{
				*b++ = 0;
				dur = std::atof(b);
			}
			const SDL_Scancode c = keyFromName(a);
			if (c != SDL_SCANCODE_UNKNOWN)
				g_script.push_back({std::atof(tok), dur, c});
		}
	}
	if (const char *r = std::getenv("CTR_PC64_REPEAT"))
	{
		char buf[128];
		std::snprintf(buf, sizeof buf, "%s", r);
		char *a = std::strchr(buf, ':');
		if (a)
		{
			*a++ = 0;
			char *b = std::strchr(a, ':');
			if (b)
				*b++ = 0;
			g_repeatKey = keyFromName(buf);
			g_repeatPeriod = std::atof(a);
			g_repeatFrom = b ? std::atof(b) : 0;
		}
	}
}

void updateKeys(double t)
{
	bool next[SDL_SCANCODE_COUNT] = {};
	for (const KeyEvent &e : g_script)
		if (t >= e.t && t < e.t + e.dur)
			next[e.code] = true;
	if (g_repeatKey != SDL_SCANCODE_UNKNOWN && g_repeatPeriod > 0 && t >= g_repeatFrom)
	{
		const double phase = std::fmod(t - g_repeatFrom, g_repeatPeriod);
		if (phase < 0.15)
			next[g_repeatKey] = true;
	}
	for (int i = 0; i < SDL_SCANCODE_COUNT; ++i)
	{
		if (next[i] != g_keys[i])
			std::fprintf(stderr, "[pc64] %.2f s tecla %s %s\n", t, SDL_GetScancodeName(SDL_Scancode(i)), next[i] ? "pulsada" : "soltada");
		g_keys[i] = next[i];
	}
}

// ---------------------------------------------------------------- vigilante
void *watchMain(void *)
{
	const double limit = std::getenv("CTR_PC64_SECONDS") ? std::atof(std::getenv("CTR_PC64_SECONDS")) : 90.0;
	const double stallLimit = std::getenv("CTR_PC64_STALL") ? std::atof(std::getenv("CTR_PC64_STALL")) : 10.0;
	unsigned last = g_heartbeat.load();
	double lastChange = nowSeconds(), lastReport = 0;
	for (;;)
	{
		usleep(20000);
		const double t = nowSeconds();
		updateKeys(t - g_start);
		const unsigned beat = g_heartbeat.load();
		if (beat != last)
		{
			last = beat;
			lastChange = t;
		}
		if (t - lastReport >= 5.0)
		{
			lastReport = t;
			std::fprintf(stderr, "[pc64] %.1f s: %u VBlanks, fase %s\n", t - g_start, beat, g_phase);
		}
		if (t - lastChange >= stallLimit)
		{
			std::fprintf(stderr, "[pc64] VIGÍA: %.1f s sin VBlank (fase %s, %u VBlanks): se detiene para gdb\n", t - lastChange, g_phase, beat);
			std::fflush(nullptr);
			raise(SIGTRAP);
			_exit(3);
		}
		if (t - g_start >= limit)
		{
			std::fprintf(stderr, "[pc64] fin por tiempo (%.0f s, %u VBlanks, fase %s)\n", limit, beat, g_phase);
			std::fflush(nullptr);
			_exit(0);
		}
	}
	return nullptr;
}

// ---------------------------------------------------------------- pila estática del juego
constexpr size_t kGameStackBytes = 32u << 20;
alignas(4096) unsigned char g_gameStack[kGameStackBytes];

struct GameArgs
{
	int argc;
	char **argv;
	int result;
};

void gameEntry(void *p)
{
	GameArgs *a = (GameArgs *)p;
	a->result = CTR_NxNativeMain(a->argc, a->argv);
}

} // namespace

#if defined(__x86_64__)
extern "C" void pc64RunOnStack(void (*fn)(void *), void *arg, void *stackTop);
asm(R"(
    .text
    .globl pc64RunOnStack
    .type pc64RunOnStack, @function
pc64RunOnStack:
    pushq %rbp
    movq %rsp, %rbp
    pushq %rbx
    movq %rsp, %rbx
    movq %rdx, %rsp
    andq $-16, %rsp
    movq %rdi, %rax
    movq %rsi, %rdi
    callq *%rax
    movq %rbx, %rsp
    popq %rbx
    popq %rbp
    retq
    .size pc64RunOnStack, .-pc64RunOnStack
)");
#else
// Referencia de 32 bits: sin Ptr32, la pila del sistema vale.
static void pc64RunOnStack(void (*fn)(void *), void *arg, void *) { fn(arg); }
#endif

extern "C" void nxPhase(const char *name)
{
	g_phase = name;
	std::fprintf(stderr, "[nx:fase] %s (%.3f s)\n", name, nowSeconds() - g_start);
	std::fflush(stderr);
}

extern "C" void nxHeartbeat(void) { g_heartbeat.fetch_add(1, std::memory_order_relaxed); }

extern "C" const bool *pc64Keyboard(const bool *) { return g_keys; }

int main(int argc, char **argv)
{
	g_start = nowSeconds();
	setvbuf(stdout, nullptr, _IOLBF, 0);
	parseScript();
	std::fprintf(stderr, "[pc64] imagen 0x%lx, base Ptr32 0x%lx, pila del juego 0x%lx\n", (unsigned long)(uintptr_t)__executable_start,
	             (unsigned long)CtrPtr32_Base(), (unsigned long)(uintptr_t)g_gameStack);
	pthread_t watch;
	pthread_create(&watch, nullptr, watchMain, nullptr);
	GameArgs args{argc, argv, 1};
	pc64RunOnStack(gameEntry, &args, g_gameStack + kGameStackBytes);
	std::fprintf(stderr, "[pc64] el juego terminó (código %d)\n", args.result);
	std::fflush(nullptr);
	_exit(args.result);
}
