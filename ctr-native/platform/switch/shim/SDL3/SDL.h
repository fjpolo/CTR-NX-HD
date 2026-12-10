#ifndef CTR_NX_SDL_SHIM_H
#define CTR_NX_SDL_SHIM_H
// CTR-NX: lo mínimo de SDL3 que usa la capa nativa de ctr-native (native_platform.c, native_input.c,
// native_audio.c, native_perf.c), implementado sobre libnx en platform/switch/nx_sdl.cpp.
//   - tiempos: armGetSystemTick (19,2 MHz)
//   - eventos: salida pedida por el sistema (applet), mandos conectados/desconectados
//   - mandos: HID (portátil + mandos 1-4), mapeo posicional (B = abajo = Cruz)
//   - audio: un hilo propio (núcleo 0) que pide muestras a la función de ctr-native y las manda a audout
// Sin teclado ni ventana (la pantalla la lleva el renderizador deko3d, platform/switch/nx_renderer.inc).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SDLCALL
#define SDL_MAIN_HANDLED_SHIM 1

typedef int8_t Sint8;
typedef uint8_t Uint8;
typedef int16_t Sint16;
typedef uint16_t Uint16;
typedef int32_t Sint32;
typedef uint32_t Uint32;
typedef int64_t Sint64;
typedef uint64_t Uint64;

#define SDL_memset memset
#define SDL_memcpy memcpy
void SDL_free(void *p);

// ---------------------------------------------------------------- inicio
#define SDL_INIT_AUDIO   0x00000010u
#define SDL_INIT_VIDEO   0x00000020u
#define SDL_INIT_HAPTIC  0x00001000u
#define SDL_INIT_GAMEPAD 0x00002000u
bool SDL_Init(Uint32 flags);
bool SDL_InitSubSystem(Uint32 flags);
void SDL_QuitSubSystem(Uint32 flags);
void SDL_Quit(void);
const char *SDL_GetError(void);
const char *SDL_GetBasePath(void);

#define SDL_HINT_AUDIO_DRIVER              "SDL_AUDIO_DRIVER"
#define SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES "SDL_AUDIO_DEVICE_SAMPLE_FRAMES"
#define SDL_HINT_WINDOW_ALLOW_TOPMOST      "SDL_WINDOW_ALLOW_TOPMOST"
const char *SDL_GetHint(const char *name);
bool SDL_SetHint(const char *name, const char *value);

// ---------------------------------------------------------------- tiempo
Uint64 SDL_GetPerformanceCounter(void);
Uint64 SDL_GetPerformanceFrequency(void);
void SDL_DelayPrecise(Uint64 ns);

// ---------------------------------------------------------------- ventana (la pantalla es fija: 1280x720)
typedef struct SDL_Window SDL_Window;
typedef Uint64 SDL_WindowFlags;
#define SDL_WINDOW_FULLSCREEN 0x1ull
#define SDL_WINDOW_OPENGL     0x2ull
#define SDL_WINDOW_RESIZABLE  0x20ull
typedef struct SDL_Rect
{
	int x, y, w, h;
} SDL_Rect;
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *window);
bool SDL_SetWindowFullscreen(SDL_Window *window, bool fullscreen);
bool SDL_GetWindowSize(SDL_Window *window, int *w, int *h);
void SDL_DestroyWindow(SDL_Window *window);
bool SDL_HideCursor(void);
bool SDL_ShowCursor(void);

// ---------------------------------------------------------------- teclado (no hay: todo suelto)
#define SDL_SCANCODE_C            6
#define SDL_SCANCODE_V            25
#define SDL_SCANCODE_X            27
#define SDL_SCANCODE_Z            29
#define SDL_SCANCODE_RETURN       40
#define SDL_SCANCODE_SPACE        44
#define SDL_SCANCODE_LEFTBRACKET  47
#define SDL_SCANCODE_RIGHTBRACKET 48
#define SDL_SCANCODE_F1           58
#define SDL_SCANCODE_F2           59
#define SDL_SCANCODE_F3           60
#define SDL_SCANCODE_F4           61
#define SDL_SCANCODE_F5           62
#define SDL_SCANCODE_F6           63
#define SDL_SCANCODE_F7           64
#define SDL_SCANCODE_F8           65
#define SDL_SCANCODE_F9           66
#define SDL_SCANCODE_F10          67
#define SDL_SCANCODE_F11          68
#define SDL_SCANCODE_F12          69
#define SDL_SCANCODE_RIGHT        79
#define SDL_SCANCODE_LEFT         80
#define SDL_SCANCODE_DOWN         81
#define SDL_SCANCODE_UP           82
#define SDL_SCANCODE_LCTRL        224
#define SDL_SCANCODE_LSHIFT       225
#define SDL_SCANCODE_LALT         226
#define SDL_SCANCODE_RCTRL        228
#define SDL_SCANCODE_RSHIFT       229
#define SDL_SCANCODE_RALT         230
const bool *SDL_GetKeyboardState(int *numkeys);

// ---------------------------------------------------------------- mandos
typedef Uint32 SDL_JoystickID;
typedef struct SDL_Gamepad SDL_Gamepad;
typedef struct SDL_Joystick SDL_Joystick;
typedef enum SDL_GamepadButton
{
	SDL_GAMEPAD_BUTTON_INVALID = -1,
	SDL_GAMEPAD_BUTTON_SOUTH,
	SDL_GAMEPAD_BUTTON_EAST,
	SDL_GAMEPAD_BUTTON_WEST,
	SDL_GAMEPAD_BUTTON_NORTH,
	SDL_GAMEPAD_BUTTON_BACK,
	SDL_GAMEPAD_BUTTON_GUIDE,
	SDL_GAMEPAD_BUTTON_START,
	SDL_GAMEPAD_BUTTON_LEFT_STICK,
	SDL_GAMEPAD_BUTTON_RIGHT_STICK,
	SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
	SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
	SDL_GAMEPAD_BUTTON_DPAD_UP,
	SDL_GAMEPAD_BUTTON_DPAD_DOWN,
	SDL_GAMEPAD_BUTTON_DPAD_LEFT,
	SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
	SDL_GAMEPAD_BUTTON_COUNT
} SDL_GamepadButton;
typedef enum SDL_GamepadAxis
{
	SDL_GAMEPAD_AXIS_INVALID = -1,
	SDL_GAMEPAD_AXIS_LEFTX,
	SDL_GAMEPAD_AXIS_LEFTY,
	SDL_GAMEPAD_AXIS_RIGHTX,
	SDL_GAMEPAD_AXIS_RIGHTY,
	SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
	SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
	SDL_GAMEPAD_AXIS_COUNT
} SDL_GamepadAxis;
SDL_JoystickID *SDL_GetGamepads(int *count);
bool SDL_IsGamepad(SDL_JoystickID id);
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id);
void SDL_CloseGamepad(SDL_Gamepad *gamepad);
bool SDL_GamepadConnected(SDL_Gamepad *gamepad);
SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *gamepad);
SDL_JoystickID SDL_GetJoystickID(SDL_Joystick *joystick);
bool SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button);
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis);
bool SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low, Uint16 high, Uint32 ms);
int SDL_AddGamepadMappingsFromFile(const char *file);

// ---------------------------------------------------------------- eventos
typedef enum SDL_EventType
{
	SDL_EVENT_FIRST = 0,
	SDL_EVENT_QUIT = 0x100,
	SDL_EVENT_WINDOW_RESIZED = 0x206,
	SDL_EVENT_WINDOW_CLOSE_REQUESTED = 0x210,
	SDL_EVENT_WINDOW_ENTER_FULLSCREEN = 0x217,
	SDL_EVENT_WINDOW_LEAVE_FULLSCREEN = 0x218,
	SDL_EVENT_KEY_DOWN = 0x300,
	SDL_EVENT_KEY_UP = 0x301,
	SDL_EVENT_GAMEPAD_ADDED = 0x653,
	SDL_EVENT_GAMEPAD_REMOVED = 0x654,
} SDL_EventType;
typedef struct SDL_GamepadDeviceEvent
{
	Uint32 type;
	SDL_JoystickID which;
} SDL_GamepadDeviceEvent;
typedef struct SDL_WindowEvent
{
	Uint32 type;
	Sint32 data1, data2;
} SDL_WindowEvent;
typedef struct SDL_KeyboardEvent
{
	Uint32 type;
	int scancode;
	bool repeat;
} SDL_KeyboardEvent;
typedef union SDL_Event
{
	Uint32 type;
	SDL_GamepadDeviceEvent gdevice;
	SDL_WindowEvent window;
	SDL_KeyboardEvent key;
	Uint8 padding[64];
} SDL_Event;
bool SDL_PollEvent(SDL_Event *event);
void SDL_PumpEvents(void);

// ---------------------------------------------------------------- audio (flujo con función de llamada)
typedef Uint32 SDL_AudioDeviceID;
typedef enum SDL_AudioFormat
{
	SDL_AUDIO_UNKNOWN = 0,
	SDL_AUDIO_S16 = 0x8010
} SDL_AudioFormat;
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ((SDL_AudioDeviceID)0xFFFFFFFFu)
typedef struct SDL_AudioSpec
{
	SDL_AudioFormat format;
	int channels;
	int freq;
} SDL_AudioSpec;
typedef struct SDL_AudioStream SDL_AudioStream;
typedef void(SDLCALL *SDL_AudioStreamCallback)(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount);
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec, SDL_AudioStreamCallback callback, void *userdata);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream);
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID devid, SDL_AudioSpec *spec, int *sample_frames);
bool SDL_GetAudioStreamFormat(SDL_AudioStream *stream, SDL_AudioSpec *src_spec, SDL_AudioSpec *dst_spec);
const char *SDL_GetCurrentAudioDriver(void);
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream);
void SDL_DestroyAudioStream(SDL_AudioStream *stream);
bool SDL_LockAudioStream(SDL_AudioStream *stream);
bool SDL_UnlockAudioStream(SDL_AudioStream *stream);
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len);
int SDL_GetAudioStreamQueued(SDL_AudioStream *stream);
bool SDL_ClearAudioStream(SDL_AudioStream *stream);

#ifdef __cplusplus
}
#endif

#endif
