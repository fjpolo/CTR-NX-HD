// CTR-NX: implementación sobre libnx del SDL3 mínimo de platform/switch/shim/SDL3/SDL.h.
#include <SDL3/SDL.h>

#include "nx_threads.h"
#include "nx_display.h"
#include "nx_menu.h"

#include <switch.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef CTR_NX_ROOT
#define CTR_NX_ROOT "sdmc:/switch/ctr-nx"
#endif

extern "C" {

void SDL_free(void *p) { std::free(p); }

bool SDL_Init(Uint32) { return true; }
bool SDL_InitSubSystem(Uint32) { return true; }
void SDL_QuitSubSystem(Uint32) {}
void SDL_Quit(void) {}
const char *SDL_GetError(void) { return "(libnx)"; }
const char *SDL_GetBasePath(void) { return CTR_NX_ROOT "/"; }

const char *SDL_GetHint(const char *) { return "nx"; }
bool SDL_SetHint(const char *, const char *) { return true; }

// ---------------------------------------------------------------- tiempo
Uint64 SDL_GetPerformanceCounter(void) { return armGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return armGetSystemTickFreq(); }
void SDL_DelayPrecise(Uint64 ns) { svcSleepThread((s64)ns); }

// ---------------------------------------------------------------- ventana
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *) { return SDL_WINDOW_FULLSCREEN; }
bool SDL_SetWindowFullscreen(SDL_Window *, bool) { return true; }
bool SDL_GetWindowSize(SDL_Window *, int *w, int *h)
{
	if (w)
		*w = 1280;
	if (h)
		*h = 720;
	return true;
}
void SDL_DestroyWindow(SDL_Window *) {}
bool SDL_HideCursor(void) { return true; }
bool SDL_ShowCursor(void) { return true; }

static bool s_keyboard[512];
const bool *SDL_GetKeyboardState(int *numkeys)
{
	if (numkeys)
		*numkeys = 512;
	return s_keyboard;
}

} // extern "C"

// ---------------------------------------------------------------- mandos
// Id 1: jugador 1 (portátil o mando 1). Ids 2-4: mandos 2-4.
namespace {

constexpr int kPads = 4;

struct NxPad
{
	PadState pad;
	HidNpadIdType id;
	bool connected;
	bool reported;
	// vibración
	HidVibrationDeviceHandle vib[2];
	u32 vibStyle;
	int vibCount;
	u64 vibEnd;
	bool vibOn;
};

NxPad s_pads[kPads];
bool s_padsReady = false;
bool s_quitSent = false;

void padsInit()
{
	if (s_padsReady)
		return;
	padConfigureInput(kPads, HidNpadStyleSet_NpadStandard);
	padInitialize(&s_pads[0].pad, HidNpadIdType_No1, HidNpadIdType_Handheld);
	s_pads[0].id = HidNpadIdType_No1;
	static const HidNpadIdType ids[] = {HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4};
	for (int i = 1; i < kPads; ++i)
	{
		padInitialize(&s_pads[i].pad, ids[i - 1]);
		s_pads[i].id = ids[i - 1];
	}
	for (int i = 0; i < kPads; ++i)
	{
		padUpdate(&s_pads[i].pad);
		s_pads[i].connected = padIsConnected(&s_pads[i].pad);
		s_pads[i].reported = s_pads[i].connected;
	}
	s_padsReady = true;
}

void padsUpdate()
{
	for (int i = 0; i < kPads; ++i)
	{
		padUpdate(&s_pads[i].pad);
		s_pads[i].connected = padIsConnected(&s_pads[i].pad);
	}
}

NxPad *fromGamepad(SDL_Gamepad *g)
{
	const uintptr_t v = (uintptr_t)g;
	if (v < 1 || v > kPads)
		return nullptr;
	return &s_pads[v - 1];
}

HidNpadIdType activeNpadId(NxPad &p)
{
	// El jugador 1 puede ser el portátil (Joy-Con puestos) o el mando 1.
	if (&p == &s_pads[0] && (hidGetNpadStyleSet(HidNpadIdType_Handheld) & HidNpadStyleTag_NpadHandheld))
		return HidNpadIdType_Handheld;
	return p.id;
}

void vibrateSend(NxPad &p, float low, float high)
{
	const HidNpadIdType id = activeNpadId(p);
	const u32 style = hidGetNpadStyleSet(id);
	if (!style)
		return;
	if (style != p.vibStyle)
	{
		HidNpadStyleTag tag = HidNpadStyleTag_NpadFullKey;
		if (style & HidNpadStyleTag_NpadHandheld)
			tag = HidNpadStyleTag_NpadHandheld;
		else if (style & HidNpadStyleTag_NpadJoyDual)
			tag = HidNpadStyleTag_NpadJoyDual;
		else if (style & HidNpadStyleTag_NpadFullKey)
			tag = HidNpadStyleTag_NpadFullKey;
		else if (style & HidNpadStyleTag_NpadJoyLeft)
			tag = HidNpadStyleTag_NpadJoyLeft;
		else if (style & HidNpadStyleTag_NpadJoyRight)
			tag = HidNpadStyleTag_NpadJoyRight;
		const int count = (tag == HidNpadStyleTag_NpadJoyLeft || tag == HidNpadStyleTag_NpadJoyRight) ? 1 : 2;
		if (R_FAILED(hidInitializeVibrationDevices(p.vib, count, id, tag)))
		{
			p.vibCount = 0;
			p.vibStyle = style;
			return;
		}
		p.vibCount = count;
		p.vibStyle = style;
	}
	if (!p.vibCount)
		return;
	HidVibrationValue v[2];
	for (int i = 0; i < 2; ++i)
	{
		v[i].amp_low = low;
		v[i].freq_low = 160.0f;
		v[i].amp_high = high;
		v[i].freq_high = 320.0f;
	}
	hidSendVibrationValues(p.vib, v, p.vibCount);
}

void vibrateExpire()
{
	const u64 now = armGetSystemTick();
	for (NxPad &p : s_pads)
	{
		if (p.vibOn && now >= p.vibEnd)
		{
			vibrateSend(p, 0.f, 0.f);
			p.vibOn = false;
		}
	}
}

} // namespace

extern "C" {

SDL_JoystickID *SDL_GetGamepads(int *count)
{
	padsInit();
	padsUpdate();
	SDL_JoystickID *ids = (SDL_JoystickID *)std::calloc(kPads + 1, sizeof(SDL_JoystickID));
	int n = 0;
	for (int i = 0; i < kPads; ++i)
	{
		if (s_pads[i].connected)
		{
			ids[n++] = (SDL_JoystickID)(i + 1);
			s_pads[i].reported = true;
		}
	}
	if (count)
		*count = n;
	return ids;
}

bool SDL_IsGamepad(SDL_JoystickID id) { return id >= 1 && id <= kPads; }
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id) { return SDL_IsGamepad(id) ? (SDL_Gamepad *)(uintptr_t)id : nullptr; }
void SDL_CloseGamepad(SDL_Gamepad *g)
{
	if (NxPad *p = fromGamepad(g))
	{
		if (p->vibOn)
		{
			vibrateSend(*p, 0.f, 0.f);
			p->vibOn = false;
		}
	}
}
bool SDL_GamepadConnected(SDL_Gamepad *g)
{
	NxPad *p = fromGamepad(g);
	return p && p->connected;
}
SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *g) { return (SDL_Joystick *)g; }
SDL_JoystickID SDL_GetJoystickID(SDL_Joystick *j) { return (SDL_JoystickID)(uintptr_t)j; }

// Mapeo POSICIONAL (como DON/REO/BT): B (abajo) = Cruz, A (derecha) = Círculo, Y (izquierda) = Cuadrado,
// X (arriba) = Triángulo, L/R = L1/R1, ZL/ZR = L2/R2, -/+ = Select/Start.
bool SDL_GetGamepadButton(SDL_Gamepad *g, SDL_GamepadButton button)
{
	NxPad *p = fromGamepad(g);
	if (!p || (!p->connected && !(p == &s_pads[0] && nxAutoActive())))
		return false;
	if (nxMenuBlocksPad()) // menú del port abierto (o sus botones aún pulsados al cerrarlo)
		return false;
	u64 b = padGetButtons(&p->pad) | (p == &s_pads[0] ? u64(nxAutoButtons()) : 0);
	if ((b & (HidNpadButton_Minus | HidNpadButton_Plus)) == (HidNpadButton_Minus | HidNpadButton_Plus))
		b &= ~u64(HidNpadButton_Minus | HidNpadButton_Plus); // − y + juntos son del menú del port, no del juego
	else if ((b & (HidNpadButton_Minus | HidNpadButton_B)) == (HidNpadButton_Minus | HidNpadButton_B))
	{
		// − + B: turbo-skip intros (4 Hz Start + Cross pulse)
		const bool pulse = ((armGetSystemTick() / (armGetSystemTickFreq() / 8)) & 1) != 0;
		b = pulse ? (HidNpadButton_Plus | HidNpadButton_B) : 0;
	}
	switch (button)
	{
	case SDL_GAMEPAD_BUTTON_SOUTH: return b & HidNpadButton_B;
	case SDL_GAMEPAD_BUTTON_EAST: return b & HidNpadButton_A;
	case SDL_GAMEPAD_BUTTON_WEST: return b & HidNpadButton_Y;
	case SDL_GAMEPAD_BUTTON_NORTH: return b & HidNpadButton_X;
	case SDL_GAMEPAD_BUTTON_BACK: return b & HidNpadButton_Minus;
	case SDL_GAMEPAD_BUTTON_START: return b & HidNpadButton_Plus;
	case SDL_GAMEPAD_BUTTON_LEFT_STICK: return b & HidNpadButton_StickL;
	case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return b & HidNpadButton_StickR;
	case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return b & (HidNpadButton_L | HidNpadButton_LeftSL);
	case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return b & (HidNpadButton_R | HidNpadButton_RightSR);
	case SDL_GAMEPAD_BUTTON_DPAD_UP: return b & HidNpadButton_Up;
	case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return b & HidNpadButton_Down;
	case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return b & HidNpadButton_Left;
	case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return b & HidNpadButton_Right;
	default: return false;
	}
}

Sint16 SDL_GetGamepadAxis(SDL_Gamepad *g, SDL_GamepadAxis axis)
{
	NxPad *p = fromGamepad(g);
	if (!p || !p->connected || nxMenuBlocksPad())
		return 0;
	auto clamp16 = [](int v) -> Sint16 { return (Sint16)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v)); };
	switch (axis)
	{
	case SDL_GAMEPAD_AXIS_LEFTX: return clamp16(padGetStickPos(&p->pad, 0).x);
	case SDL_GAMEPAD_AXIS_LEFTY: return clamp16(-padGetStickPos(&p->pad, 0).y); // libnx: y hacia arriba; SDL: hacia abajo
	case SDL_GAMEPAD_AXIS_RIGHTX: return clamp16(padGetStickPos(&p->pad, 1).x);
	case SDL_GAMEPAD_AXIS_RIGHTY: return clamp16(-padGetStickPos(&p->pad, 1).y);
	case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return (padGetButtons(&p->pad) & HidNpadButton_ZL) ? 32767 : 0;
	case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return (padGetButtons(&p->pad) & HidNpadButton_ZR) ? 32767 : 0;
	default: return 0;
	}
}

bool SDL_RumbleGamepad(SDL_Gamepad *g, Uint16 low, Uint16 high, Uint32 ms)
{
	NxPad *p = fromGamepad(g);
	if (!p || !p->connected)
		return false;
	const float l = float(low) / 65535.f, h = float(high) / 65535.f;
	vibrateSend(*p, l * 0.8f, h * 0.8f);
	p->vibOn = low || high;
	p->vibEnd = armGetSystemTick() + armNsToTicks(u64(ms) * 1000000ull);
	return true;
}

int SDL_AddGamepadMappingsFromFile(const char *) { return 0; }

// ---------------------------------------------------------------- eventos
bool SDL_PollEvent(SDL_Event *event)
{
	padsInit();
	if (!s_quitSent && (!appletMainLoop() || nxMenuQuitRequested()))
	{
		s_quitSent = true;
		std::memset(event, 0, sizeof(*event));
		event->type = SDL_EVENT_QUIT;
		std::fprintf(stderr, "[nx] el sistema pide salir\n");
		return true;
	}
	padsUpdate();
	vibrateExpire();
	for (int i = 0; i < kPads; ++i)
	{
		NxPad &p = s_pads[i];
		if (p.connected != p.reported)
		{
			p.reported = p.connected;
			std::memset(event, 0, sizeof(*event));
			event->type = p.connected ? SDL_EVENT_GAMEPAD_ADDED : SDL_EVENT_GAMEPAD_REMOVED;
			event->gdevice.which = (SDL_JoystickID)(i + 1);
			std::fprintf(stderr, "[nx:input] mando %d %s\n", i + 1, p.connected ? "conectado" : "desconectado");
			return true;
		}
	}
	return false;
}

void SDL_PumpEvents(void) {}

} // extern "C"

// ---------------------------------------------------------------- audio
// ctr-native produce 44 100 Hz estéreo s16 (SPU + XA) desde su función de llamada; audout de la Switch solo admite
// 48 000 Hz. Hilo NxAudio (núcleo 1): por cada búfer de audout pide a ctr-native las muestras de 44,1 kHz que
// faltan (con el cerrojo del flujo, como SDL) y las remuestrea (interpolación lineal) a 48 kHz.
struct SDL_AudioStream
{
	SDL_AudioSpec spec;
	SDL_AudioStreamCallback callback;
	void *userdata;
	RMutex lock;
	// FIFO de entrada (44,1 kHz) que llena la función de llamada con SDL_PutAudioStreamData
	Sint16 fifo[8192 * 2];
	int fifoFrames;
	std::atomic<bool> run;
	bool started;
	Thread thread;
	double phase; // posición fraccionaria entre prevL/R y la siguiente muestra
	float prevL, prevR;
};

namespace {

constexpr u32 kOutRate = 48000;
constexpr u32 kOutFrames = 768; // 16 ms por búfer
constexpr int kOutBuffers = 4;
SDL_AudioStream s_stream;
bool s_streamOpen = false;
bool s_audoutReady = false;

void audioThread(void *arg)
{
	SDL_AudioStream *st = (SDL_AudioStream *)arg;
	nxThreadPinSelf("NxAudio");
	static AudioOutBuffer outs[kOutBuffers];
	const size_t bytes = (kOutFrames * 4 + 0xFFF) & ~size_t(0xFFF);
	for (int i = 0; i < kOutBuffers; ++i)
	{
		void *mem = aligned_alloc(0x1000, bytes);
		std::memset(mem, 0, bytes);
		outs[i] = AudioOutBuffer{};
		outs[i].buffer = mem;
		outs[i].buffer_size = bytes;
		outs[i].data_size = kOutFrames * 4;
		audoutAppendAudioOutBuffer(&outs[i]);
	}
	const double step = double(st->spec.freq) / double(kOutRate); // muestras de entrada por muestra de salida
	u64 silentFrames = 0, totalFrames = 0, lastLog = armGetSystemTick();
	while (st->run.load(std::memory_order_acquire))
	{
		AudioOutBuffer *released = nullptr;
		u32 count = 0;
		if (R_FAILED(audoutWaitPlayFinish(&released, &count, 100000000ull)) || !released)
			continue;
		Sint16 *out = (Sint16 *)released->buffer;
		// Muestras de entrada necesarias para kOutFrames de salida.
		const int need = int(std::ceil(st->phase + step * kOutFrames)) + 1;
		if (nxMenuAudioPaused())
		{
			// Menú del port abierto: el juego está en pausa; silencio sin consumir ni mezclar.
			std::memset(out, 0, kOutFrames * 4);
			released->data_size = kOutFrames * 4;
			audoutAppendAudioOutBuffer(released);
			continue;
		}
		rmutexLock(&st->lock);
		if (st->fifoFrames < need && st->callback)
		{
			const int missing = need - st->fifoFrames;
			st->callback(st->userdata, st, missing * 4, missing * 4);
		}
		int avail = st->fifoFrames;
		int consumed = 0;
		double phase = st->phase;
		float pl = st->prevL, pr = st->prevR;
		u32 i = 0;
		for (; i < kOutFrames; ++i)
		{
			while (phase >= 1.0)
			{
				if (consumed >= avail)
					break;
				pl = st->fifo[consumed * 2];
				pr = st->fifo[consumed * 2 + 1];
				++consumed;
				phase -= 1.0;
			}
			if (phase >= 1.0 || consumed >= avail)
				break;
			const float nl = st->fifo[consumed * 2], nr = st->fifo[consumed * 2 + 1];
			const float f = float(phase);
			out[i * 2] = (Sint16)(pl + (nl - pl) * f);
			out[i * 2 + 1] = (Sint16)(pr + (nr - pr) * f);
			phase += step;
		}
		if (consumed > 0)
		{
			std::memmove(st->fifo, st->fifo + consumed * 2, size_t(avail - consumed) * 4);
			st->fifoFrames = avail - consumed;
		}
		st->phase = phase;
		st->prevL = pl;
		st->prevR = pr;
		rmutexUnlock(&st->lock);
		const int volume = nxMenuVolume();
		if (volume < 100)
			for (u32 k = 0; k < i * 2; ++k)
				out[k] = (Sint16)((int(out[k]) * volume) / 100);
		if (i < kOutFrames)
		{
			std::memset(out + i * 2, 0, (kOutFrames - i) * 4);
			silentFrames += kOutFrames - i;
		}
		totalFrames += kOutFrames;
		released->data_size = kOutFrames * 4;
		audoutAppendAudioOutBuffer(released);
		const u64 now = armGetSystemTick();
		if (armTicksToNs(now - lastLog) > 10000000000ull)
		{
			if (silentFrames)
				std::fprintf(stderr, "[nx:audio] silencio %.1f%% en 10 s\n", 100.0 * double(silentFrames) / double(totalFrames));
			silentFrames = totalFrames = 0;
			lastLog = now;
		}
	}
}

} // namespace

extern "C" {

SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID, const SDL_AudioSpec *spec, SDL_AudioStreamCallback callback, void *userdata)
{
	if (s_streamOpen || !spec)
		return nullptr;
	if (!s_audoutReady)
	{
		Result rc = audoutInitialize();
		if (R_FAILED(rc))
		{
			std::fprintf(stderr, "[nx:audio] audoutInitialize 0x%X\n", rc);
			return nullptr;
		}
		rc = audoutStartAudioOut();
		if (R_FAILED(rc))
		{
			std::fprintf(stderr, "[nx:audio] audoutStartAudioOut 0x%X\n", rc);
			audoutExit();
			return nullptr;
		}
		s_audoutReady = true;
		std::fprintf(stderr, "[nx:audio] audout %u Hz, %u canales\n", audoutGetSampleRate(), audoutGetChannelCount());
	}
	SDL_AudioStream *st = &s_stream;
	st->spec = *spec;
	st->callback = callback;
	st->userdata = userdata;
	rmutexInit(&st->lock);
	st->fifoFrames = 0;
	st->phase = 1.0;
	st->prevL = st->prevR = 0.f;
	st->started = false;
	s_streamOpen = true;
	return st;
}

SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *) { return 1; }
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID, SDL_AudioSpec *spec, int *frames)
{
	if (spec)
	{
		spec->format = SDL_AUDIO_S16;
		spec->channels = 2;
		spec->freq = (int)kOutRate;
	}
	if (frames)
		*frames = (int)kOutFrames;
	return true;
}
bool SDL_GetAudioStreamFormat(SDL_AudioStream *st, SDL_AudioSpec *src, SDL_AudioSpec *dst)
{
	if (src)
		*src = st->spec;
	if (dst)
		SDL_GetAudioDeviceFormat(1, dst, nullptr);
	return true;
}
const char *SDL_GetCurrentAudioDriver(void) { return "audout"; }

bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *st)
{
	if (st->started)
		return true;
	st->run.store(true);
	// Prioridad 0x2A (más que el juego): si el audio espera al juego se oye entrecortado.
	if (R_FAILED(threadCreate(&st->thread, audioThread, st, nullptr, 0x10000, 0x2A, 0)))
	{
		st->run.store(false);
		return false;
	}
	threadStart(&st->thread);
	st->started = true;
	return true;
}

void SDL_DestroyAudioStream(SDL_AudioStream *st)
{
	if (!st || !s_streamOpen)
		return;
	if (st->started)
	{
		st->run.store(false);
		threadWaitForExit(&st->thread);
		threadClose(&st->thread);
		st->started = false;
	}
	if (s_audoutReady)
	{
		audoutStopAudioOut();
		audoutExit();
		s_audoutReady = false;
	}
	s_streamOpen = false;
}

bool SDL_LockAudioStream(SDL_AudioStream *st)
{
	rmutexLock(&st->lock);
	return true;
}
bool SDL_UnlockAudioStream(SDL_AudioStream *st)
{
	rmutexUnlock(&st->lock);
	return true;
}

bool SDL_PutAudioStreamData(SDL_AudioStream *st, const void *buf, int len)
{
	const int frames = len / 4;
	const int room = int(sizeof(st->fifo) / 4) - st->fifoFrames;
	const int n = frames < room ? frames : room;
	if (n > 0)
	{
		std::memcpy(st->fifo + st->fifoFrames * 2, buf, size_t(n) * 4);
		st->fifoFrames += n;
	}
	return true;
}

int SDL_GetAudioStreamQueued(SDL_AudioStream *st) { return st->fifoFrames * 4; }

bool SDL_ClearAudioStream(SDL_AudioStream *st)
{
	st->fifoFrames = 0;
	return true;
}

} // extern "C"
