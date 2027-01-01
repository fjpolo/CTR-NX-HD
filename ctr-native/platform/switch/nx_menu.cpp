// CTR-NX: menú del port (− y + a la vez) y ajustes. Mismo esquema que REO-NX y TMB-NX: Dear ImGui (MIT,
// platform/switch/imgui) dibujado con deko3d encima de la imagen presentada; aquí solo se usan sus listas de dibujo
// y su fuente (la navegación es propia: cruceta, A, B, L/R). Aspecto de CTR: naranja y amarillo sobre azul noche.
#include "nx_menu.h"
#include "nx_update.h"
#include "nx_display.h"
#include "nx_dk_shaders.h"

#include "imgui.h"

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cfloat>

extern "C" int NxModern3D_DumpCurrentLevelTextures(void);

namespace
{

// ------------------------------------------------------------------------------------------------ ajustes
NxSettings g_set{3, 2, 1, 1, 0, 100, 1, 60, 0, 1};
NxSettings g_saved = g_set, g_defaults = g_set;
int g_activeScale = 2;
const char *kIniPath = CTR_NX_ROOT "/ajustes.ini";

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void settingsSave()
{
	if (!std::memcmp(&g_set, &g_saved, sizeof g_set))
		return;
	if (FILE *f = std::fopen(kIniPath, "w"))
	{
		std::fprintf(f, "# CTR-NX: ajustes del menú − y + (se pueden borrar: vuelven los de env.txt)\n");
		std::fprintf(f, "escala=%d\nfiltro_pantalla=%d\nfiltro_texturas=%d\nformato=%d\nfps=%d\nvolumen=%d\nactualizaciones=%d\n"
		             "imagenes_por_segundo=%d\ntramado=%d\nmodern_3d=%d\n", g_set.scale, g_set.screenFilter, g_set.texFilter, g_set.aspect, g_set.showFps,
		             g_set.volume, g_set.checkUpdates, g_set.fpsTarget, g_set.dither, g_set.modern3d);
		std::fclose(f);
		g_saved = g_set;
		std::fprintf(stderr, "[nx:menú] ajustes guardados en %s\n", kIniPath);
	}
}

// ------------------------------------------------------------------------------------------------ idioma
bool g_english = false;
const char *T(const char *es, const char *en) { return g_english ? en : es; }

void detectLanguage()
{
	if (R_SUCCEEDED(setInitialize()))
	{
		u64 code = 0;
		SetLanguage l;
		if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &l)))
			g_english = !(l == SetLanguage_ES || l == SetLanguage_ES419);
		setExit();
	}
}

// ------------------------------------------------------------------------------------------------ estado del menú
std::atomic<bool> g_open{false}, g_block{false}, g_quit{false};
bool g_comboHeld = false;
int g_section = 0, g_row[3] = {};
bool g_confirmQuit = false;
char g_status[160] = "";
PadState g_pad;
bool g_padReady = false;
u64 g_held = 0, g_prevHeld = 0;
u64 g_repeatAt = 0;
u64 g_openedAt = 0;

// FPS (imágenes del juego por segundo)
u64 g_fpsStart = 0;
int g_fpsFrames = 0;
float g_fps = 0;

constexpr int kSections = 3;

u64 ticksPerSec() { return armGetSystemTickFreq(); }

void padPoll()
{
	if (!g_padReady)
	{
		// La pantalla de inicio llega antes que la capa de mandos (nx_sdl): sin padConfigureInput no se lee ningún
		// botón. Se configura aquí también (nx_sdl lo repite luego con los mismos valores) y se lee cualquier mando.
		padConfigureInput(4, HidNpadStyleSet_NpadStandard);
		padInitializeAny(&g_pad);
		g_padReady = true;
	}
	padUpdate(&g_pad);
	g_prevHeld = g_held;
	g_held = padGetButtons(&g_pad) | nxAutoButtons();
	// Palanca izquierda como cruceta.
	const HidAnalogStickState st = padGetStickPos(&g_pad, 0);
	if (st.y > 16000)
		g_held |= HidNpadButton_Up;
	if (st.y < -16000)
		g_held |= HidNpadButton_Down;
	if (st.x < -16000)
		g_held |= HidNpadButton_Left;
	if (st.x > 16000)
		g_held |= HidNpadButton_Right;
}

bool pressed(u64 b) { return (g_held & b) && !(g_prevHeld & b); }

// Cruceta con repetición al mantener.
bool pressedRepeat(u64 b)
{
	if (pressed(b))
	{
		g_repeatAt = armGetSystemTick() + ticksPerSec() * 35 / 100;
		return true;
	}
	if ((g_held & b) && armGetSystemTick() >= g_repeatAt)
	{
		g_repeatAt = armGetSystemTick() + ticksPerSec() / 9;
		return true;
	}
	return false;
}

void openMenu()
{
	g_open = true;
	g_block = true;
	g_confirmQuit = false;
	g_status[0] = 0;
	g_openedAt = armGetSystemTick();
	std::fprintf(stderr, "[nx:menú] abierto\n");
}

void closeMenu()
{
	g_open = false;
	settingsSave();
	std::fprintf(stderr, "[nx:menú] cerrado\n");
}

// ------------------------------------------------------------------------------------------------ filas
struct Row
{
	enum Kind
	{
		Choice,
		Action,
		Info
	} kind;
	char label[64];
	char value[64];
	const char *help;
	float track; // >= 0: barra (volumen)
	int id;
};

enum RowId
{
	kRowPreset,
	kRowModern3d,
	kRowDumpTex,
	kRowScale,
	kRowScreenFilter,
	kRowTexFilter,
	kRowDither,
	kRowAspect,
	kRowFps,
	kRowFpsTarget,
	kRowVolume,
	kRowUpdates,
	kRowUpdateNow,
	kRowResume,
	kRowDefaults,
	kRowQuit,
	kRowInfo,
};

int rowsOf(int section, Row *rows)
{
	int n = 0;
	auto add = [&](Row::Kind k, int id, const char *label, const char *help) -> Row & {
		Row &r = rows[n++];
		r = Row{};
		r.kind = k;
		r.id = id;
		r.track = -1;
		std::snprintf(r.label, sizeof r.label, "%s", label);
		r.help = help;
		return r;
	};
	switch (section)
	{
	case 0:
	{
		const bool isClassic = (g_set.modern3d == 0 && g_set.scale == 1 && g_set.screenFilter == 3 && g_set.texFilter == 0 &&
		                        g_set.dither == 1 && g_set.aspect == 0 && g_set.fpsTarget == 30);
		const bool isEnhanced = (g_set.modern3d == 0 && g_set.scale >= 3 && g_set.screenFilter == 2 && g_set.texFilter == 1 &&
		                         g_set.dither == 0 && g_set.fpsTarget == 60);
		const bool isModern3d = (g_set.modern3d == 1 && g_set.scale >= 3 && g_set.fpsTarget == 60);
		Row &pr = add(Row::Choice, kRowPreset, T("Modo gráfico", "Graphics mode"),
		              T("3D Moderno: Z-buffer, iluminación real, 16:9 sin estirar. Mejorado: PS1 en HD. Clásico: PS1 original.",
		                "Modern 3D: Z-buffer, real-time 3D lighting, true 16:9. Enhanced: HD PS1. Classic: authentic PS1."));
		std::snprintf(pr.value, sizeof pr.value, "%s",
		              isModern3d ? T("3D MODERNO", "MODERN 3D") :
		              isEnhanced ? T("MEJORADO", "ENHANCED") :
		              isClassic  ? T("CLÁSICO", "CLASSIC") : T("PERSONALIZADO", "CUSTOM"));
		Row &m3 = add(Row::Choice, kRowModern3d, T("Motor 3D moderno", "Modern 3D engine"),
		              T("Renderiza la pista en 3D real en la GPU con iluminación, niebla, Z-buffer y 16:9 real.",
		                "Renders the track in true GPU 3D with lighting, specular, fog, Z-buffer and true 16:9."));
		std::snprintf(m3.value, sizeof m3.value, "%s", g_set.modern3d ? T("SÍ", "ON") : "NO");
		add(Row::Action, kRowDumpTex, T("Volcar texturas de pista", "Dump track textures"),
		    T("Exporta las texturas de la pista actual a sdmc:/switch/ctr-nx/modern/dump/ para crear packs HD.",
		      "Exports the current track's textures to sdmc:/switch/ctr-nx/modern/dump/ for HD texture packs."));
		Row &s = add(Row::Choice, kRowScale, T("Resolución interna", "Internal resolution"),
		             T("Cuántas veces la resolución de la PS1 se dibuja el juego (x3 = 1920x1440). Más alta: más nítido y más trabajo de GPU.",
		               "How many times the PS1 resolution the game is drawn at (x3 = 1920x1440). Higher: sharper and more GPU work."));
		std::snprintf(s.value, sizeof s.value, "x%d  (%dx%d)", g_set.scale, 640 * g_set.scale, 480 * g_set.scale);
		Row &f = add(Row::Choice, kRowScreenFilter, T("Filtro de pantalla", "Screen filter"),
		             T("Nítido, Suave (bilineal), Mejorado (nitidez + color vivo) o Scanlines CRT.",
		               "Sharp, Smooth (bilinear), Enhanced (unsharp + vibrance) or CRT Scanlines."));
		const char *sfNames[] = {T("NÍTIDO", "SHARP"), T("SUAVE", "SMOOTH"), T("MEJORADO", "ENHANCED"), "CRT"};
		std::snprintf(f.value, sizeof f.value, "%s", sfNames[clampi(g_set.screenFilter, 0, 3)]);
		Row &t = add(Row::Choice, kRowTexFilter, T("Filtro de texturas", "Texture filter"),
		             T("Original: texturas pixeladas como en la PS1. Suave: filtro bilineal en las texturas.",
		               "Original: pixelated textures as on the PS1. Smooth: bilinear texture filtering."));
		std::snprintf(t.value, sizeof t.value, "%s", g_set.texFilter ? T("SUAVE", "SMOOTH") : T("ORIGINAL", "ORIGINAL"));
		Row &dt = add(Row::Choice, kRowDither, T("Tramado PS1", "PS1 dithering"),
		              T("Activado: patrón 4x4 clásico de PS1. Desactivado: degradados limpios de 24 bits.",
		                "On: classic PS1 4x4 dither pattern. Off: clean 24-bit gradients."));
		std::snprintf(dt.value, sizeof dt.value, "%s", g_set.dither ? T("SÍ", "ON") : "NO");
		Row &a = add(Row::Choice, kRowAspect, T("Formato de imagen", "Aspect ratio"),
		             T("4:3 es la imagen original con bandas a los lados. 16:9 la estira a toda la pantalla.",
		               "4:3 is the original picture with side bars. 16:9 stretches it to the whole screen."));
		std::snprintf(a.value, sizeof a.value, "%s", g_set.aspect ? T("16:9  ESTIRADA", "16:9  STRETCHED") : "4:3  ORIGINAL");
		Row &ft = add(Row::Choice, kRowFpsTarget, T("Imágenes por segundo", "Frame rate"),
		              T("60: fluido (recomendado). 30: como la PS1 original. El juego va a la misma velocidad en los dos.",
		                "60: smooth (recommended). 30: like the original PS1. The game runs at the same speed in both."));
		std::snprintf(ft.value, sizeof ft.value, "%d FPS", g_set.fpsTarget);
		Row &c = add(Row::Choice, kRowFps, T("Contador de FPS", "FPS counter"),
		             T("Muestra las imágenes por segundo del juego en la esquina superior izquierda.",
		               "Shows the game's frames per second in the top left corner."));
		std::snprintf(c.value, sizeof c.value, "%s", g_set.showFps ? T("SÍ", "ON") : "NO");
		break;
	}
	case 1:
	{
		Row &v = add(Row::Choice, kRowVolume, T("Volumen", "Volume"),
		             T("Volumen general del juego (música, efectos y voces).", "Overall game volume (music, effects and voices)."));
		std::snprintf(v.value, sizeof v.value, "%d %%", g_set.volume);
		v.track = float(g_set.volume) / 100.f;
		break;
	}
	default:
	{
		add(Row::Action, kRowResume, T("Volver al juego", "Back to the game"),
		    T("Cierra el menú y sigue la partida (también con B o con − y +).", "Closes the menu and resumes (also B, or − and +)."));
		add(Row::Action, kRowDefaults, T("Restablecer ajustes", "Restore defaults"),
		    T("Vuelve a los valores de fábrica del port.", "Back to the port's default values."));
		Row &q = add(Row::Action, kRowQuit, T("Salir del juego", "Quit the game"),
		             T("Cierra CTR y vuelve al menú de homebrew. Lo no guardado se pierde.",
		               "Closes CTR and returns to the homebrew menu. Unsaved progress is lost."));
		if (g_confirmQuit)
			std::snprintf(q.value, sizeof q.value, "%s", T("PULSA A OTRA VEZ", "PRESS A AGAIN"));
		Row &u = add(Row::Choice, kRowUpdates, T("Buscar actualizaciones", "Check for updates"),
		             T("Al arrancar, busca en internet una versión nueva del port (solo el NRO; tu disco y tus partidas no se tocan).",
		               "At startup, looks online for a new version of the port (only the NRO; your disc and saves are never touched)."));
		std::snprintf(u.value, sizeof u.value, "%s", g_set.checkUpdates ? T("SÍ", "ON") : "NO");
		Row &w = add(Row::Action, kRowUpdateNow, T("Actualización", "Update"),
		             T("Estado de la actualización automática. A: buscar, descargar o reiniciar en la versión nueva según el caso.",
		               "Automatic update status. A: check, download or restart into the new version, as it applies."));
		nxUpdateStatus(g_english ? 1 : 0, w.value, sizeof w.value);
		Row &i = add(Row::Info, kRowInfo, T("Versión", "Version"), "");
		std::snprintf(i.value, sizeof i.value, "CTR-NX %s · deko3d", CTR_NX_VERSION);
		break;
	}
	}
	return n;
}

const char *sectionName(int s)
{
	switch (s)
	{
	case 0: return T("IMAGEN", "PICTURE");
	case 1: return T("SONIDO", "SOUND");
	default: return T("SISTEMA", "SYSTEM");
	}
}

// dir: -1 / +1 (izquierda / derecha), 0 (A). Devuelve true si cambió un ajuste.
bool stepRow(const Row &r, int dir)
{
	const int d = dir == 0 ? 1 : dir;
	switch (r.id)
	{
	case kRowPreset:
	{
		const bool isModern3d = (g_set.modern3d == 1 && g_set.scale >= 3 && g_set.fpsTarget == 60);
		const bool isEnhanced = (g_set.modern3d == 0 && g_set.scale >= 3 && g_set.screenFilter == 2 && g_set.texFilter == 1 &&
		                         g_set.dither == 0 && g_set.fpsTarget == 60);
		if (isModern3d)
		{
			g_set.modern3d = 0;
			g_set.scale = 3;
			g_set.screenFilter = 2;
			g_set.texFilter = 1;
			g_set.dither = 0;
			g_set.aspect = 1;
			g_set.fpsTarget = 60;
		}
		else if (isEnhanced)
		{
			g_set.modern3d = 0;
			g_set.scale = 1;
			g_set.screenFilter = 3;
			g_set.texFilter = 0;
			g_set.dither = 1;
			g_set.aspect = 0;
			g_set.fpsTarget = 30;
		}
		else
		{
			g_set.modern3d = 1;
			g_set.scale = 3;
			g_set.screenFilter = 2;
			g_set.texFilter = 1;
			g_set.dither = 0;
			g_set.aspect = 1;
			g_set.fpsTarget = 60;
		}
		return true;
	}
	case kRowModern3d: g_set.modern3d ^= 1; return true;
	case kRowDumpTex:
		if (dir == 0)
		{
			const int n = NxModern3D_DumpCurrentLevelTextures();
			std::snprintf(g_status, sizeof g_status, n > 0 ? T("Texturas volcadas: %d", "Dumped textures: %d") : T("Entra en una pista primero.", "Enter a track first."), n);
		}
		return false;
	case kRowScale:
		g_set.scale = dir == 0 ? (g_set.scale % 4) + 1 : clampi(g_set.scale + d, 1, 4);
		return true;
	case kRowScreenFilter:
		g_set.screenFilter = dir == 0 ? (g_set.screenFilter + 1) % 4 : (g_set.screenFilter + d + 4) % 4;
		return true;
	case kRowTexFilter: g_set.texFilter ^= 1; return true;
	case kRowDither: g_set.dither ^= 1; return true;
	case kRowAspect: g_set.aspect ^= 1; return true;
	case kRowFps: g_set.showFps ^= 1; return true;
	case kRowFpsTarget: g_set.fpsTarget = g_set.fpsTarget == 60 ? 30 : 60; return true;
	case kRowUpdates: g_set.checkUpdates ^= 1; return true;
	case kRowUpdateNow:
		if (dir == 0 && nxUpdateAction(g_english ? 1 : 0))
		{
			std::fprintf(stderr, "[nx:menú] salir para abrir la versión nueva\n");
			g_quit = true;
			closeMenu();
		}
		return false;
	case kRowVolume:
		if (dir == 0)
			return false;
		g_set.volume = clampi(g_set.volume + d * 10, 0, 100);
		return true;
	case kRowResume:
		if (dir == 0)
			closeMenu();
		return false;
	case kRowDefaults:
		if (dir == 0)
		{
			g_set = g_defaults;
			std::snprintf(g_status, sizeof g_status, "%s", T("Ajustes restablecidos.", "Defaults restored."));
			return true;
		}
		return false;
	case kRowQuit:
		if (dir == 0)
		{
			if (g_confirmQuit)
			{
				std::fprintf(stderr, "[nx:menú] salir del juego\n");
				g_quit = true;
				closeMenu();
			}
			else
				g_confirmQuit = true;
		}
		return false;
	default: return false;
	}
}

// ------------------------------------------------------------------------------------------------ deko3d
struct Block
{
	DkMemBlock mem = nullptr;
	u8 *cpu = nullptr;
	DkGpuAddr gpu = 0;
};

constexpr u32 kVtxBytes = 512 * 1024; // por ranura (el renderizador tiene 2 imágenes en vuelo)
constexpr u32 kSlotsMax = 4;

DkDevice g_dev = nullptr;
Block g_code, g_ubo, g_desc, g_vtx, g_staging;
DkShader g_vsh, g_fsh;
DkMemBlock g_fontMem = nullptr;
DkImage g_font{};
DkImageView g_fontView{};
u32 g_fontW = 0, g_fontH = 0;
bool g_gpuReady = false, g_gpuFailed = false;
bool g_imguiReady = false;
ImFont *g_uiFont = nullptr;
u64 g_lastTick = 0;

u32 alignUp(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

Block makeBlock(u32 size, u32 flags)
{
	Block b;
	DkMemBlockMaker m;
	dkMemBlockMakerDefaults(&m, g_dev, alignUp(size, DK_MEMBLOCK_ALIGNMENT));
	m.flags = flags;
	b.mem = dkMemBlockCreate(&m);
	if (!b.mem)
		return {};
	b.cpu = (u8 *)dkMemBlockGetCpuAddr(b.mem);
	b.gpu = dkMemBlockGetGpuAddr(b.mem);
	return b;
}

bool loadShader(DkShader &sh, const u8 *data, u32 &codeOff)
{
	struct Header
	{
		u32 magic, header_sz, control_sz, code_sz, programs_off, num_programs;
	} h;
	std::memcpy(&h, data, sizeof(h));
	if (h.magic != 0x48534B44u)
		return false;
	std::memcpy(g_code.cpu + codeOff, data + h.control_sz, h.code_sz);
	DkShaderMaker m;
	dkShaderMakerDefaults(&m, g_code.mem, codeOff);
	m.control = data;
	dkShaderInitialize(&sh, &m);
	codeOff += alignUp(h.code_sz, DK_SHADER_CODE_ALIGNMENT);
	return dkShaderIsValid(&sh);
}

bool gpuInit(DkDevice device)
{
	if (g_gpuReady)
		return true;
	if (g_gpuFailed)
		return false;
	g_gpuFailed = true;
	g_dev = device;
	const u32 flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
	g_code = makeBlock(alignUp(sizeof(kUiVsh), DK_SHADER_CODE_ALIGNMENT) + alignUp(sizeof(kUiFsh), DK_SHADER_CODE_ALIGNMENT) +
	                       DK_SHADER_CODE_UNUSABLE_SIZE,
	                   flags | DkMemBlockFlags_Code);
	g_ubo = makeBlock(256, flags);
	g_desc = makeBlock(64, flags);
	g_vtx = makeBlock(kVtxBytes * kSlotsMax, flags);
	if (!g_code.mem || !g_ubo.mem || !g_desc.mem || !g_vtx.mem)
	{
		std::fprintf(stderr, "[nx:menú] sin memoria de GPU para el menú\n");
		return false;
	}
	u32 off = 0;
	if (!loadShader(g_vsh, kUiVsh, off) || !loadShader(g_fsh, kUiFsh, off))
	{
		std::fprintf(stderr, "[nx:menú] shaders del menú no válidos\n");
		return false;
	}
	DkSampler s;
	dkSamplerDefaults(&s);
	s.minFilter = DkFilter_Linear;
	s.magFilter = DkFilter_Linear;
	s.wrapMode[0] = s.wrapMode[1] = s.wrapMode[2] = DkWrapMode_ClampToEdge;
	DkSamplerDescriptor sd;
	dkSamplerDescriptorInitialize(&sd, &s);
	std::memcpy(g_desc.cpu + 32, &sd, sizeof(sd));
	g_gpuReady = true;
	g_gpuFailed = false;
	return true;
}

// Peticiones de textura de ImGui (RendererHasTextures): el atlas de la fuente, subido entero.
void textures(DkQueue queue, DkCmdBuf cmd, ImDrawData *data)
{
	if (!data->Textures)
		return;
	for (ImTextureData *t : *data->Textures)
	{
		if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates)
		{
			const u32 w = u32(t->Width), h = u32(t->Height);
			if (t->Format != ImTextureFormat_RGBA32 || !w || !h)
			{
				t->SetStatus(ImTextureStatus_OK);
				continue;
			}
			// Pasa pocas veces (primera apertura, tamaños nuevos): se espera a la GPU antes de tocar la imagen y el búfer.
			dkQueueWaitIdle(queue);
			if (w != g_fontW || h != g_fontH)
			{
				if (g_fontMem)
					dkMemBlockDestroy(g_fontMem);
				DkImageLayoutMaker lm;
				dkImageLayoutMakerDefaults(&lm, g_dev);
				lm.format = DkImageFormat_RGBA8_Unorm;
				lm.dimensions[0] = w;
				lm.dimensions[1] = h;
				DkImageLayout layout;
				dkImageLayoutInitialize(&layout, &lm);
				DkMemBlockMaker mm;
				dkMemBlockMakerDefaults(&mm, g_dev, alignUp(u32(dkImageLayoutGetSize(&layout)), DK_MEMBLOCK_ALIGNMENT));
				mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
				g_fontMem = dkMemBlockCreate(&mm);
				dkImageInitialize(&g_font, &layout, g_fontMem, 0);
				dkImageViewDefaults(&g_fontView, &g_font);
				DkImageDescriptor d;
				dkImageDescriptorInitialize(&d, &g_fontView, false, false);
				std::memcpy(g_desc.cpu, &d, sizeof(d));
				g_fontW = w;
				g_fontH = h;
				if (g_staging.mem)
					dkMemBlockDestroy(g_staging.mem);
				g_staging = makeBlock(w * h * 4u, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
			}
			std::memcpy(g_staging.cpu, t->GetPixels(), size_t(w) * h * 4u);
			const DkCopyBuf src{g_staging.gpu, 0, 0};
			const DkImageRect rect{0, 0, 0, w, h, 1};
			dkCmdBufCopyBufferToImage(cmd, &src, &g_fontView, &rect, 0);
			dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
			t->SetTexID(ImTextureID(1));
			t->SetStatus(ImTextureStatus_OK);
		}
		else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0)
		{
			t->SetTexID(ImTextureID_Invalid);
			t->SetStatus(ImTextureStatus_Destroyed);
		}
	}
}

void imguiInit()
{
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.Fonts->TexMinWidth = 1024;
	io.Fonts->TexMinHeight = 1024;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
	io.BackendPlatformName = "ctr-nx";
	io.BackendRendererName = "ctr-nx deko3d";
	// Fuente compartida de la consola (latín con tildes y eñes); si no, la de ImGui.
	if (R_SUCCEEDED(plInitialize(PlServiceType_User)))
	{
		PlFontData data{};
		if (R_SUCCEEDED(plGetSharedFontByType(&data, PlSharedFontType_Standard)) && data.address && data.size)
		{
			ImFontConfig config;
			config.FontDataOwnedByAtlas = false; // memoria compartida de pl
			g_uiFont = io.Fonts->AddFontFromMemoryTTF(data.address, int(data.size), 26.f, &config);
		}
	}
	if (!g_uiFont)
		g_uiFont = io.Fonts->AddFontDefault();
	g_lastTick = armGetSystemTick();
	g_imguiReady = true;
}

// ------------------------------------------------------------------------------------------------ dibujo
constexpr ImU32 rgba(int r, int g, int b, int a = 255) { return IM_COL32(r, g, b, a); }

const ImU32 kOrange = rgba(255, 128, 0);
const ImU32 kYellow = rgba(255, 214, 40);

ImVec2 textSize(float size, const char *s) { return g_uiFont->CalcTextSizeA(size, FLT_MAX, 0.f, s); }


void textWrapped(ImDrawList *dl, float size, ImVec2 p, ImU32 col, const char *s, float width)
{
	dl->AddText(g_uiFont, size, p, col, s, nullptr, width);
}

// ---- Estética de los menús de CTR: paneles oscuros con marco cian, texto naranja-amarillo con contorno, barra
// roja en la opción elegida y banderas a cuadros. Todo dibujado con formas y la fuente del sistema (sin recursos del juego).
const ImU32 kCyan = rgba(150, 232, 244);
const ImU32 kCyanDark = rgba(36, 104, 124);
const ImU32 kPanelTop = rgba(44, 54, 78, 230);
const ImU32 kPanelBottom = rgba(16, 20, 34, 240);
const ImU32 kBarRed = rgba(186, 24, 14);
const ImU32 kBarRed2 = rgba(236, 72, 36);
const ImU32 kOutline = rgba(64, 12, 0);
const ImU32 kWhite = rgba(244, 246, 250);

// Texto al estilo CTR: sombra, contorno granate y relleno naranja abajo / amarillo arriba.
void ctrText(ImDrawList *dl, float size, ImVec2 p, const char *s, ImU32 top = kYellow, ImU32 bottom = kOrange)
{
	const float o = std::max(1.5f, size * 0.06f);
	dl->AddText(g_uiFont, size, ImVec2(p.x + o * 2.2f, p.y + o * 2.6f), rgba(0, 0, 0, 150), s);
	for (int dy = -1; dy <= 1; ++dy)
		for (int dx = -1; dx <= 1; ++dx)
			if (dx || dy)
				dl->AddText(g_uiFont, size, ImVec2(p.x + dx * o, p.y + dy * o), kOutline, s);
	const ImVec2 ts = textSize(size, s);
	dl->AddText(g_uiFont, size, p, bottom, s);
	const ImVec4 clip(p.x - 8.f, p.y - 8.f, p.x + ts.x + 8.f, p.y + ts.y * 0.55f);
	dl->AddText(g_uiFont, size, p, top, s, nullptr, 0.f, &clip);
}

void ctrTextCentered(ImDrawList *dl, float size, float cx, float y, const char *s, ImU32 top = kYellow, ImU32 bottom = kOrange)
{
	ctrText(dl, size, ImVec2(cx - textSize(size, s).x * 0.5f, y), s, top, bottom);
}

// Texto claro con sombra (ayudas y valores).
void plainText(ImDrawList *dl, float size, ImVec2 p, ImU32 col, const char *s)
{
	dl->AddText(g_uiFont, size, ImVec2(p.x + 2, p.y + 2), rgba(0, 0, 0, 160), s);
	dl->AddText(g_uiFont, size, p, col, s);
}

// Panel con sombra, degradado y doble marco cian.
void ctrPanel(ImDrawList *dl, ImVec2 a, ImVec2 b)
{
	dl->AddRectFilled(ImVec2(a.x + 14, a.y + 14), ImVec2(b.x + 14, b.y + 14), rgba(0, 0, 0, 120));
	dl->AddRectFilledMultiColor(a, b, kPanelTop, kPanelTop, kPanelBottom, kPanelBottom);
	dl->AddRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3), kCyan, 0.f, 0, 3.f);
	dl->AddRect(ImVec2(a.x + 2, a.y + 2), ImVec2(b.x - 2, b.y - 2), kCyanDark, 0.f, 0, 1.5f);
}

// Franja a cuadros (blanco y negro), recortada al rectángulo.
void checkerStrip(ImDrawList *dl, ImVec2 a, ImVec2 b, float cell, float scroll = 0.f)
{
	dl->PushClipRect(a, b, true);
	const float off = std::fmod(scroll, cell * 2.f);
	int row = 0;
	for (float y = a.y; y < b.y; y += cell, ++row)
	{
		int col = 0;
		for (float x = a.x - off; x < b.x; x += cell, ++col)
			dl->AddRectFilled(ImVec2(x, y), ImVec2(x + cell, y + cell), ((row + col) & 1) ? rgba(20, 20, 24) : rgba(236, 236, 240));
	}
	dl->PopClipRect();
}

// Bandera a cuadros ondeando a toda pantalla (fondo de la pantalla de inicio).
void wavingFlag(ImDrawList *dl, float W, float H, float t)
{
	constexpr int kNx = 16, kNy = 10;
	const float cw = W / (kNx - 2), ch = H / (kNy - 2);
	auto pos = [&](int i, int j) {
		const float x = (i - 1) * cw + std::sin(t * 1.7f + j * 0.55f + i * 0.2f) * 16.f;
		const float y = (j - 1) * ch + std::sin(t * 2.1f + i * 0.48f) * 22.f;
		return ImVec2(x, y);
	};
	for (int j = 0; j < kNy; ++j)
		for (int i = 0; i < kNx; ++i)
		{
			const float shade = 0.72f + 0.28f * std::sin(t * 2.1f + i * 0.48f + 1.2f);
			const bool white = ((i + j) & 1) == 0;
			const int v = int((white ? 225.f : 60.f) * shade);
			dl->AddQuadFilled(pos(i, j), pos(i + 1, j), pos(i + 1, j + 1), pos(i, j + 1), rgba(v, v, std::min(255, v + 8)));
		}
}

// Barra roja de la opción elegida (como la de los menús del juego).
void selectBar(ImDrawList *dl, ImVec2 a, ImVec2 b)
{
	dl->AddRectFilledMultiColor(a, b, kBarRed2, kBarRed2, kBarRed, kBarRed);
	dl->AddRect(a, b, rgba(255, 170, 120, 200), 0.f, 0, 1.5f);
}

void ctrArrow(ImDrawList *dl, ImVec2 c, float s, int dir, ImU32 col)
{
	const ImVec2 p0 = dir < 0 ? ImVec2(c.x - s, c.y) : ImVec2(c.x + s, c.y);
	const ImVec2 p1 = dir < 0 ? ImVec2(c.x + s * 0.7f, c.y - s) : ImVec2(c.x - s * 0.7f, c.y - s);
	const ImVec2 p2 = dir < 0 ? ImVec2(c.x + s * 0.7f, c.y + s) : ImVec2(c.x - s * 0.7f, c.y + s);
	dl->AddTriangleFilled(ImVec2(p0.x + 2, p0.y + 2), ImVec2(p1.x + 2, p1.y + 2), ImVec2(p2.x + 2, p2.y + 2), rgba(0, 0, 0, 150));
	dl->AddTriangleFilled(p0, p1, p2, col);
}

// Botón de la consola dibujado (círculo con letra) para las ayudas del pie.
float buttonHint(ImDrawList *dl, ImVec2 p, const char *button, const char *label)
{
	const float r = 15.f;
	dl->AddCircleFilled(ImVec2(p.x + r, p.y + r), r, rgba(230, 232, 238));
	const ImVec2 bs = textSize(20.f, button);
	dl->AddText(g_uiFont, 20.f, ImVec2(p.x + r - bs.x * 0.5f, p.y + r - bs.y * 0.5f), rgba(20, 22, 30), button);
	plainText(dl, 21.f, ImVec2(p.x + 2 * r + 8, p.y + 3), kWhite, label);
	return p.x + 2 * r + 8 + textSize(21.f, label).x + 28.f;
}

float uiSeconds()
{
	static u64 start = 0;
	const u64 now = armGetSystemTick();
	if (!start)
		start = now;
	return float(double(now - start) / double(ticksPerSec()));
}

void drawMenu(ImDrawList *dl, float W, float H)
{
	// Velo sobre la partida en pausa.
	dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), rgba(0, 0, 0, 140));
	const float pw = 860.f, ph = 590.f;
	const ImVec2 a((W - pw) * 0.5f, (H - ph) * 0.5f), b(a.x + pw, a.y + ph);
	ctrPanel(dl, a, b);

	// Cabecera: franja a cuadros, título y subtítulo.
	checkerStrip(dl, ImVec2(a.x + 4, a.y + 4), ImVec2(b.x - 4, a.y + 22), 9.f, uiSeconds() * 18.f);
	ctrText(dl, 46.f, ImVec2(a.x + 28, a.y + 28), "CTR-NX");
	const char *sub = T("MENÚ DEL PORT", "PORT MENU");
	plainText(dl, 22.f, ImVec2(b.x - textSize(22.f, sub).x - 28, a.y + 46), kCyan, sub);

	// Secciones (L / R).
	const float tabsY = a.y + 92.f;
	float x = a.x + 28.f;
	plainText(dl, 22.f, ImVec2(x, tabsY + 8), kCyan, "L");
	x += 30.f;
	for (int s = 0; s < kSections; ++s)
	{
		const char *name = sectionName(s);
		const ImVec2 ts = textSize(28.f, name);
		const ImVec2 ta(x, tabsY), tb(x + ts.x + 32, tabsY + 42);
		if (s == g_section)
		{
			selectBar(dl, ta, tb);
			ctrText(dl, 28.f, ImVec2(x + 16, tabsY + 6), name);
		}
		else
			plainText(dl, 28.f, ImVec2(x + 16, tabsY + 6), rgba(150, 160, 180), name);
		x = tb.x + 12.f;
	}
	plainText(dl, 22.f, ImVec2(x + 4, tabsY + 8), kCyan, "R");
	dl->AddLine(ImVec2(a.x + 20, tabsY + 54), ImVec2(b.x - 20, tabsY + 54), kCyanDark, 2.f);

	// Filas.
	Row rows[12];
	const int n = rowsOf(g_section, rows);
	int &sel = g_row[g_section];
	sel = clampi(sel, 0, n - 1);
	float y = tabsY + 68.f;
	const float rx0 = a.x + 24.f, rx1 = b.x - 24.f;
	for (int i = 0; i < n; ++i)
	{
		const Row &r = rows[i];
		const float rh = r.track >= 0 ? 66.f : 46.f;
		const bool on = i == sel && r.kind != Row::Info;
		if (on)
			selectBar(dl, ImVec2(rx0, y), ImVec2(rx1, y + rh - 6));
		if (r.kind == Row::Info)
			plainText(dl, 25.f, ImVec2(rx0 + 14, y + 7), rgba(150, 160, 180), r.label);
		else if (on)
			ctrText(dl, 27.f, ImVec2(rx0 + 14, y + 5), r.label);
		else
			ctrText(dl, 27.f, ImVec2(rx0 + 14, y + 5), r.label, rgba(255, 236, 170), rgba(230, 150, 60));
		if (r.value[0])
		{
			const ImVec2 vs = textSize(25.f, r.value);
			float vx = rx1 - 16 - vs.x;
			if (r.kind == Row::Choice)
			{
				vx -= 26.f;
				ctrArrow(dl, ImVec2(rx1 - 20, y + 20), 8.f, +1, on ? kYellow : kCyan);
				ctrArrow(dl, ImVec2(vx - 16, y + 20), 8.f, -1, on ? kYellow : kCyan);
			}
			plainText(dl, 25.f, ImVec2(vx, y + 7), r.kind == Row::Info ? rgba(150, 160, 180) : on ? kWhite : kCyan, r.value);
		}
		if (r.track >= 0)
		{
			const ImVec2 t0(rx0 + 16, y + 44), t1(rx1 - 16, y + 52);
			dl->AddRectFilled(t0, t1, rgba(0, 0, 0, 140));
			dl->AddRectFilledMultiColor(t0, ImVec2(t0.x + (t1.x - t0.x) * r.track, t1.y), kOrange, kYellow, kYellow, kOrange);
			dl->AddRect(t0, t1, kCyanDark, 0.f, 0, 1.f);
		}
		y += rh;
	}

	// Ayuda de la fila y estado.
	const Row &cur = rows[sel];
	const float helpY = b.y - 138.f;
	dl->AddLine(ImVec2(a.x + 20, helpY - 10), ImVec2(b.x - 20, helpY - 10), kCyanDark, 2.f);
	textWrapped(dl, 22.f, ImVec2(a.x + 34, helpY), rgba(200, 214, 230), g_status[0] ? g_status : cur.help, pw - 68.f);

	// Pie: controles.
	checkerStrip(dl, ImVec2(a.x + 4, b.y - 58), ImVec2(b.x - 4, b.y - 54), 4.f);
	float fx = a.x + 40.f;
	fx = buttonHint(dl, ImVec2(fx, b.y - 46), "A", T("Cambiar", "Change"));
	fx = buttonHint(dl, ImVec2(fx, b.y - 46), "B", T("Volver", "Back"));
	fx = buttonHint(dl, ImVec2(fx, b.y - 46), "L", T("R  Sección", "R  Section"));
	buttonHint(dl, ImVec2(fx, b.y - 46), "−", T("+  Cerrar", "+  Close"));
}

void drawFps(ImDrawList *dl)
{
	char buf[32];
	std::snprintf(buf, sizeof buf, "%.0f FPS", double(g_fps));
	const ImVec2 ts = textSize(26.f, buf);
	const ImVec2 a(14, 12), b(14 + ts.x + 26, 12 + ts.y + 12);
	dl->AddRectFilled(a, b, rgba(16, 20, 34, 190));
	dl->AddRect(a, b, kCyan, 0.f, 0, 2.f);
	const float target = float(g_set.fpsTarget) - 2.f;
	if (g_fps >= target)
		ctrText(dl, 26.f, ImVec2(a.x + 13, a.y + 6), buf);
	else
		ctrText(dl, 26.f, ImVec2(a.x + 13, a.y + 6), buf, rgba(255, 150, 120), kBarRed);
}

// Aviso del actualizador, abajo en el centro.
void drawToast(ImDrawList *dl, float W, float H, const char *msg)
{
	const ImVec2 ts = textSize(25.f, msg);
	const ImVec2 a((W - ts.x) * 0.5f - 22.f, H - 78.f), b((W + ts.x) * 0.5f + 22.f, H - 78.f + ts.y + 18.f);
	ctrPanel(dl, a, b);
	ctrText(dl, 25.f, ImVec2(a.x + 22.f, a.y + 9.f), msg);
}

// ------------------------------------------------------------------------------------------------ pantalla de inicio
std::atomic<bool> g_start{false};
int g_startSel = 0;
u64 g_startAuto = 0;     // momento de entrar solo al juego (0: no)
bool g_startTouched = false; // el jugador movió algo: no se entra solo
u64 g_startInstalled = 0;

enum StartOption
{
	kStartPlay,
	kStartUpdate,
	kStartRetry,
	kStartCancel,
};

int startOptions(int phase, int *out)
{
	int n = 0;
	if (phase == NX_UPDATE_PHASE_AVAILABLE)
		out[n++] = kStartUpdate;
	if (phase == NX_UPDATE_PHASE_DOWNLOADING)
		out[n++] = kStartCancel;
	if (phase != NX_UPDATE_PHASE_INSTALLED && phase != NX_UPDATE_PHASE_VERIFYING)
		out[n++] = kStartPlay;
	if (phase == NX_UPDATE_PHASE_OFFLINE || phase == NX_UPDATE_PHASE_FAILED || phase == NX_UPDATE_PHASE_TIMEOUT ||
	    phase == NX_UPDATE_PHASE_UNPUBLISHED)
		out[n++] = kStartRetry;
	return n;
}

const char *startOptionName(int o, const char *latest, char *buf, unsigned size)
{
	switch (o)
	{
	case kStartUpdate:
		std::snprintf(buf, size, T("ACTUALIZAR A %s", "UPDATE TO %s"), latest);
		return buf;
	case kStartRetry: return T("BUSCAR OTRA VEZ", "CHECK AGAIN");
	case kStartCancel: return T("CANCELAR DESCARGA", "CANCEL DOWNLOAD");
	default: return T("JUGAR", "PLAY");
	}
}

void leaveStart(const char *why)
{
	g_start = false;
	g_block = true; // el botón que entra al juego no le llega al juego
	std::fprintf(stderr, "[nx:inicio] %s\n", why);
}

void drawStart(ImDrawList *dl, float W, float H)
{
	const float t = uiSeconds();
	dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), rgba(6, 8, 16));
	wavingFlag(dl, W, H, t);
	dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, H), rgba(0, 0, 20, 70), rgba(0, 0, 20, 70), rgba(0, 0, 0, 170), rgba(0, 0, 0, 170));

	const float pw = 820.f, ph = 480.f;
	const ImVec2 a((W - pw) * 0.5f, 26.f), b(a.x + pw, a.y + ph);
	ctrPanel(dl, a, b);
	checkerStrip(dl, ImVec2(a.x + 4, a.y + 4), ImVec2(b.x - 4, a.y + 24), 10.f, t * 22.f);
	const float cx = W * 0.5f;
	ctrTextCentered(dl, 92.f, cx, a.y + 34.f, "CTR-NX");
	const char *sub = T("CRASH TEAM RACING  ·  NATIVO PARA NINTENDO SWITCH", "CRASH TEAM RACING  ·  NATIVE FOR NINTENDO SWITCH");
	plainText(dl, 23.f, ImVec2(cx - textSize(23.f, sub).x * 0.5f, a.y + 136.f), kWhite, sub);
	char ver[96];
	std::snprintf(ver, sizeof ver, T("Versión %s  ·  %d FPS  ·  deko3d", "Version %s  ·  %d FPS  ·  deko3d"), CTR_NX_VERSION, g_set.fpsTarget);
	plainText(dl, 21.f, ImVec2(cx - textSize(21.f, ver).x * 0.5f, a.y + 166.f), kCyan, ver);
	dl->AddLine(ImVec2(a.x + 30, a.y + 204), ImVec2(b.x - 30, a.y + 204), kCyanDark, 2.f);

	// Actualizaciones.
	const int phase = nxUpdatePhase();
	char latest[24], detail[96], line[160];
	nxUpdateLatest(latest, sizeof latest);
	nxUpdateDetail(g_english ? 1 : 0, detail, sizeof detail);
	const char *dots = (int(t * 3.f) % 3) == 0 ? "." : (int(t * 3.f) % 3) == 1 ? ".." : "...";
	switch (phase)
	{
	case NX_UPDATE_PHASE_UNAVAILABLE:
		std::snprintf(line, sizeof line, "%s", T("Actualizador no disponible: abre el juego desde el menú de homebrew.",
		                                          "Updater unavailable: open the game from the homebrew menu."));
		break;
	case NX_UPDATE_PHASE_IDLE:
		std::snprintf(line, sizeof line, "%s", T("Búsqueda de actualizaciones desactivada (menú − y +).", "Update check turned off (− and + menu)."));
		break;
	case NX_UPDATE_PHASE_CHECKING:
		std::snprintf(line, sizeof line, T("Buscando actualizaciones%s", "Checking for updates%s"), dots);
		break;
	case NX_UPDATE_PHASE_TIMEOUT:
		std::snprintf(line, sizeof line, "%s", T("El servidor no responde.", "The server does not answer."));
		break;
	case NX_UPDATE_PHASE_CURRENT:
		std::snprintf(line, sizeof line, T("Tienes la última versión (%s).", "You have the latest version (%s)."), latest[0] ? latest : CTR_NX_VERSION);
		break;
	case NX_UPDATE_PHASE_UNPUBLISHED:
		std::snprintf(line, sizeof line, "%s", T("Todavía no hay versiones publicadas.", "No versions published yet."));
		break;
	case NX_UPDATE_PHASE_OFFLINE:
		std::snprintf(line, sizeof line, "%s", T("Sin conexión a internet.", "No internet connection."));
		break;
	case NX_UPDATE_PHASE_AVAILABLE:
		std::snprintf(line, sizeof line, T("¡Nueva versión %s disponible! (tienes la %s)", "New version %s available! (you have %s)"), latest, CTR_NX_VERSION);
		break;
	case NX_UPDATE_PHASE_DOWNLOADING:
		std::snprintf(line, sizeof line, T("Descargando %s... %d %%", "Downloading %s... %d %%"), latest, int(nxUpdateProgress() * 100.f));
		break;
	case NX_UPDATE_PHASE_VERIFYING:
		std::snprintf(line, sizeof line, T("Verificando la descarga%s", "Verifying the download%s"), dots);
		break;
	case NX_UPDATE_PHASE_INSTALLED:
		std::snprintf(line, sizeof line, T("Versión %s instalada. Reiniciando...", "Version %s installed. Restarting..."), latest);
		break;
	default:
		std::snprintf(line, sizeof line, T("Error: %s", "Error: %s"), detail);
		break;
	}
	ctrText(dl, 30.f, ImVec2(a.x + 40, a.y + 222), T("ACTUALIZACIONES", "UPDATES"));
	plainText(dl, 24.f, ImVec2(a.x + 40, a.y + 266), phase == NX_UPDATE_PHASE_AVAILABLE ? kYellow : kWhite, line);
	if (phase == NX_UPDATE_PHASE_DOWNLOADING || phase == NX_UPDATE_PHASE_VERIFYING)
	{
		const ImVec2 p0(a.x + 40, a.y + 304), p1(b.x - 40, a.y + 322);
		dl->AddRectFilled(p0, p1, rgba(0, 0, 0, 150));
		const float f = phase == NX_UPDATE_PHASE_VERIFYING ? 1.f : nxUpdateProgress();
		dl->AddRectFilledMultiColor(p0, ImVec2(p0.x + (p1.x - p0.x) * f, p1.y), kOrange, kYellow, kYellow, kOrange);
		dl->AddRect(p0, p1, kCyan, 0.f, 0, 1.5f);
	}

	// Opciones (como el menú principal del juego: la elegida sobre la barra roja).
	int opts[4];
	const int n = startOptions(phase, opts);
	g_startSel = clampi(g_startSel, 0, std::max(0, n - 1));
	float y = a.y + 340.f;
	char nameBuf[64];
	for (int i = 0; i < n; ++i)
	{
		const char *name = startOptionName(opts[i], latest, nameBuf, sizeof nameBuf);
		const ImVec2 ts = textSize(34.f, name);
		if (i == g_startSel)
			selectBar(dl, ImVec2(cx - ts.x * 0.5f - 26, y - 2), ImVec2(cx + ts.x * 0.5f + 26, y + ts.y + 4));
		ctrTextCentered(dl, 34.f, cx, y, name, i == g_startSel ? kYellow : rgba(255, 236, 170), i == g_startSel ? kOrange : rgba(230, 150, 60));
		y += ts.y + 14.f;
	}
	// Aviso contra la reventa, en los tres idiomas a la vez.
	{
		static const char *const kScam[3] = {
		    "Este port es GRATUITO. Si has pagado por él, te han estafado.",
		    "This port is FREE. If you paid for it, you have been scammed.",
		    "Este port é GRATUITO. Se você pagou por ele, foi enganado.",
		};
		const float sy = b.y + 22.f;
		const ImVec2 s0(a.x, sy), s1(b.x, sy + 3 * 28.f + 16.f);
		dl->AddRectFilled(s0, s1, rgba(90, 8, 4, 210));
		dl->AddRect(s0, s1, kYellow, 0.f, 0, 2.f);
		for (int i = 0; i < 3; ++i)
			plainText(dl, 22.f, ImVec2(cx - textSize(22.f, kScam[i]).x * 0.5f, sy + 8.f + i * 28.f), i == 0 ? kYellow : kWhite, kScam[i]);
	}

	// Pie con los botones, fuera del panel.
	float fx = cx - 250.f;
	fx = buttonHint(dl, ImVec2(fx, H - 44.f), "A", T("Aceptar", "Accept"));
	fx = buttonHint(dl, ImVec2(fx, H - 44.f), "B", T("Jugar ya", "Play now"));
	buttonHint(dl, ImVec2(fx, H - 44.f), "+", T("Jugar", "Play"));
}


} // namespace

// ================================================================================================ interfaz C
extern "C" {

NxSettings *nxSettings(void) { return &g_set; }
int nxSettingsActiveScale(void) { return g_activeScale; }

void nxSettingsLoad(void)
{
	detectLanguage();
	NxSettings s;
	s.scale = clampi(nxEnvInt("CTR_NX_SCALE", 3), 1, 4);
	s.screenFilter = clampi(nxEnvInt("CTR_NX_FILTER", 2), 0, 3);
	s.texFilter = nxEnvInt("CTR_NX_TEXFILTER", 1) != 0;
	s.aspect = clampi(nxEnvInt("CTR_NX_ASPECT", 1), 0, 1);
	s.showFps = nxEnvInt("CTR_NX_FPS", 0) != 0;
	s.volume = clampi(nxEnvInt("CTR_NX_VOLUME", 100), 0, 100);
	s.checkUpdates = nxEnvInt("CTR_NX_UPDATES", 1) != 0;
	s.fpsTarget = nxEnvInt("CTR_NX_FPSTARGET", 60) == 30 ? 30 : 60;
	s.dither = nxEnvInt("CTR_NX_DITHER", 0) != 0;
	s.modern3d = nxEnvInt("CTR_NX_MODERN3D", 1) != 0;
	g_defaults = s;
	if (FILE *f = std::fopen(kIniPath, "r"))
	{
		char line[128];
		while (std::fgets(line, sizeof line, f))
		{
			char *eq = std::strchr(line, '=');
			if (line[0] == '#' || !eq)
				continue;
			*eq = 0;
			const int v = std::atoi(eq + 1);
			const auto is = [&](const char *k) { return !std::strcmp(line, k); };
			if (is("escala"))
				s.scale = clampi(v, 1, 4);
			else if (is("filtro_pantalla"))
				s.screenFilter = clampi(v, 0, 3);
			else if (is("filtro_texturas"))
				s.texFilter = v != 0;
			else if (is("formato"))
				s.aspect = clampi(v, 0, 1);
			else if (is("fps"))
				s.showFps = v != 0;
			else if (is("volumen"))
				s.volume = clampi(v, 0, 100);
			else if (is("actualizaciones"))
				s.checkUpdates = v != 0;
			else if (is("imagenes_por_segundo"))
				s.fpsTarget = v == 30 ? 30 : 60;
			else if (is("tramado"))
				s.dither = v != 0;
			else if (is("modern_3d"))
				s.modern3d = v != 0;
		}
		std::fclose(f);
		std::fprintf(stderr, "[nx:menú] ajustes de %s\n", kIniPath);
	}
	g_set = g_saved = s;
	g_activeScale = s.scale;
	std::fprintf(stderr, "[nx:menú] escala x%d, pantalla %s, texturas %s, formato %s, fps %d, volumen %d\n", s.scale,
	             s.screenFilter ? "suave" : "nítida", s.texFilter ? "suaves" : "originales", s.aspect ? "16:9" : "4:3", s.showFps, s.volume);
	std::fprintf(stderr, "[nx:menú] %d imágenes por segundo, actualizaciones %s\n", s.fpsTarget, s.checkUpdates ? "sí" : "no");
	// La búsqueda de actualizaciones la lanza la pantalla de inicio (nxStartScreenBegin).
}

void nxMenuFrame(int presented)
{
	const u64 now = armGetSystemTick();
	if (!g_fpsStart)
		g_fpsStart = now;
	if (presented)
		++g_fpsFrames;
	if (now - g_fpsStart >= ticksPerSec())
	{
		g_fps = float(double(g_fpsFrames) * double(ticksPerSec()) / double(now - g_fpsStart));
		g_fpsFrames = 0;
		g_fpsStart = now;
	}
	padPoll();
	const u64 combo = HidNpadButton_Minus | HidNpadButton_Plus;
	const bool both = (g_held & combo) == combo;
	if (both && !g_comboHeld && !g_open)
		openMenu();
	g_comboHeld = both;
	if (!g_open && g_block && !(g_held & ~u64(0) & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y | combo)))
		g_block = false;
}

int nxMenuIsOpen(void) { return g_open; }

int nxStartScreenBegin(void)
{
	if (nxEnvInt("CTR_NX_START", 1) == 0)
	{
		std::fprintf(stderr, "[nx:inicio] sin pantalla de inicio (CTR_NX_START=0)\n");
		if (g_set.checkUpdates)
			nxUpdateStart();
		return 0;
	}
	g_start = true;
	g_startSel = 0;
	g_startAuto = 0;
	g_startTouched = false;
	g_startInstalled = 0;
	std::fprintf(stderr, "[nx:inicio] pantalla de inicio (actualizaciones %s)\n", g_set.checkUpdates ? "sí" : "no");
	if (g_set.checkUpdates)
		nxUpdateStart();
	return 1;
}

int nxStartScreenPoll(void)
{
	if (!g_start)
		return 0;
	if (!appletMainLoop())
	{
		g_quit = true;
		leaveStart("el sistema cierra el programa");
		return 0;
	}
	padPoll();
	const u64 now = armGetSystemTick();
	const int phase = nxUpdatePhase();
	if (phase == NX_UPDATE_PHASE_INSTALLED)
	{
		// hbloader abre la versión nueva al salir (envSetNextLoad del actualizador).
		if (!g_startInstalled)
			g_startInstalled = now;
		else if (now - g_startInstalled > ticksPerSec() * 2)
		{
			g_quit = true;
			leaveStart("versión nueva instalada: se sale para abrirla");
			return 0;
		}
		return 1;
	}
	// No se entra solo al juego: hay que elegir JUGAR (o pulsar B / +).
	int opts[4];
	const int n = startOptions(phase, opts);
	g_startSel = clampi(g_startSel, 0, std::max(0, n - 1));
	if (n > 0 && pressedRepeat(HidNpadButton_Up))
	{
		g_startSel = (g_startSel + n - 1) % n;
		g_startTouched = true;
	}
	else if (n > 0 && pressedRepeat(HidNpadButton_Down))
	{
		g_startSel = (g_startSel + 1) % n;
		g_startTouched = true;
	}
	if (n > 0 && pressed(HidNpadButton_A))
	{
		g_startTouched = true;
		switch (opts[g_startSel])
		{
		case kStartPlay:
			leaveStart("jugar");
			return 0;
		case kStartUpdate:
			nxUpdateDownload();
			g_startSel = 0;
			break;
		case kStartRetry:
			nxUpdateRetry();
			g_startSel = 0;
			break;
		case kStartCancel:
			nxUpdateCancel();
			g_startSel = 0;
			break;
		}
	}
	if (pressed(HidNpadButton_B))
	{
		if (phase == NX_UPDATE_PHASE_DOWNLOADING)
			nxUpdateCancel();
		else
		{
			leaveStart("jugar (B)");
			return 0;
		}
	}
	if (pressed(HidNpadButton_Plus) && phase != NX_UPDATE_PHASE_DOWNLOADING && phase != NX_UPDATE_PHASE_VERIFYING)
	{
		leaveStart("jugar (+)");
		return 0;
	}
	return 1;
}

int nxMenuPoll(void)
{
	// El hilo del juego está aquí: atiende al sistema (HOME, suspensión) como haría SDL_PollEvent.
	if (!appletMainLoop())
	{
		g_quit = true;
		closeMenu();
		return 0;
	}
	padPoll();
	const u64 combo = HidNpadButton_Minus | HidNpadButton_Plus;
	const bool both = (g_held & combo) == combo;
	// La primera vuelta tras abrir no actúa (los botones del combo aún están pulsados).
	if (both && !g_comboHeld)
	{
		g_comboHeld = true;
		closeMenu();
		return 0;
	}
	g_comboHeld = both;
	bool changed = false;
	Row rows[12];
	const int n = rowsOf(g_section, rows);
	int &sel = g_row[g_section];
	auto moveSel = [&](int d) {
		int s = sel;
		for (int k = 0; k < n; ++k)
		{
			s = (s + d + n) % n;
			if (rows[s].kind != Row::Info)
				break;
		}
		if (s != sel)
		{
			sel = s;
			g_confirmQuit = false;
			g_status[0] = 0;
		}
	};
	if (pressedRepeat(HidNpadButton_Up))
		moveSel(-1);
	else if (pressedRepeat(HidNpadButton_Down))
		moveSel(+1);
	else if (pressedRepeat(HidNpadButton_Left))
		changed = stepRow(rows[sel], -1);
	else if (pressedRepeat(HidNpadButton_Right))
		changed = stepRow(rows[sel], +1);
	if (pressed(HidNpadButton_A))
		changed |= stepRow(rows[sel], 0);
	if (pressed(HidNpadButton_B))
		closeMenu();
	if (pressed(HidNpadButton_L) || pressed(HidNpadButton_ZL))
	{
		g_section = (g_section + kSections - 1) % kSections;
		g_confirmQuit = false;
		g_status[0] = 0;
	}
	if (pressed(HidNpadButton_R) || pressed(HidNpadButton_ZR))
	{
		g_section = (g_section + 1) % kSections;
		g_confirmQuit = false;
		g_status[0] = 0;
	}
	if (changed && rows[sel].id != kRowDefaults)
		g_status[0] = 0;
	return changed;
}

void nxMenuRecord(DkDevice device, DkQueue queue, DkCmdBuf cmd, const DkImageView *target, int width, int height, unsigned slot)
{
	const bool fps = g_set.showFps && !g_open;
	char toastText[160];
	const bool start = g_start.load();
	const bool toast = !g_open && !start && nxUpdateToast(g_english ? 1 : 0, toastText, sizeof toastText);
	if (!g_open && !fps && !toast && !start)
		return;
	if (!gpuInit(device))
		return;
	if (!g_imguiReady)
		imguiInit();

	ImGuiIO &io = ImGui::GetIO();
	const u64 now = armGetSystemTick();
	io.DeltaTime = std::clamp(float(double(now - g_lastTick) / double(ticksPerSec())), 1e-4f, 0.25f);
	g_lastTick = now;
	io.DisplaySize = ImVec2(float(width), float(height));
	ImGui::NewFrame();
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	if (start)
		drawStart(dl, float(width), float(height));
	else if (g_open)
		drawMenu(dl, float(width), float(height));
	else
	{
		if (fps)
			drawFps(dl);
		if (toast)
			drawToast(dl, float(width), float(height), toastText);
	}
	ImGui::Render();
	ImDrawData *data = ImGui::GetDrawData();
	if (!data)
		return;
	textures(queue, cmd, data);
	if (!g_fontMem)
		return;

	// Vértices desplegados desde las listas de índices, un dibujo por orden de ImGui.
	struct V
	{
		float x, y, u, v;
		u32 col;
	};
	const u32 maxVerts = kVtxBytes / sizeof(V);
	const u32 base = (slot % kSlotsMax) * kVtxBytes;
	V *out = (V *)(g_vtx.cpu + base);
	u32 count = 0;
	dkCmdBufBindRenderTargets(cmd, &target, 1, nullptr);
	const DkViewport vp{0.f, 0.f, float(width), float(height), 0.f, 1.f};
	dkCmdBufSetViewports(cmd, 0, &vp, 1);
	DkShader const *shaders[2] = {&g_vsh, &g_fsh};
	dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
	const float scale[4] = {2.f / float(width), 2.f / float(height), 0.f, 0.f};
	dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, g_ubo.gpu, 256);
	dkCmdBufPushConstants(cmd, g_ubo.gpu, 256, 0, sizeof(scale), scale);
	dkCmdBufBindImageDescriptorSet(cmd, g_desc.gpu, 1);
	dkCmdBufBindSamplerDescriptorSet(cmd, g_desc.gpu + 32, 1);
	dkCmdBufBarrier(cmd, DkBarrier_None, DkInvalidateFlags_Descriptors);
	dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(0, 0));
	DkRasterizerState rs;
	dkRasterizerStateDefaults(&rs);
	rs.cullMode = DkFace_None;
	dkCmdBufBindRasterizerState(cmd, &rs);
	DkColorState cs;
	dkColorStateDefaults(&cs);
	dkColorStateSetBlendEnable(&cs, 0, true);
	dkCmdBufBindColorState(cmd, &cs);
	DkColorWriteState cw;
	dkColorWriteStateDefaults(&cw);
	dkCmdBufBindColorWriteState(cmd, &cw);
	DkBlendState bs;
	dkBlendStateDefaults(&bs);
	dkBlendStateSetFactors(&bs, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One, DkBlendFactor_InvSrcAlpha);
	dkCmdBufBindBlendState(cmd, 0, &bs);
	DkDepthStencilState ds;
	dkDepthStencilStateDefaults(&ds);
	ds.depthTestEnable = 0;
	ds.depthWriteEnable = 0;
	ds.stencilTestEnable = 0;
	dkCmdBufBindDepthStencilState(cmd, &ds);
	DkVtxAttribState attribs[3];
	std::memset(attribs, 0, sizeof(attribs));
	attribs[0].offset = 0;
	attribs[0].size = DkVtxAttribSize_2x32;
	attribs[0].type = DkVtxAttribType_Float;
	attribs[1].offset = 8;
	attribs[1].size = DkVtxAttribSize_2x32;
	attribs[1].type = DkVtxAttribType_Float;
	attribs[2].offset = 16;
	attribs[2].size = DkVtxAttribSize_4x8;
	attribs[2].type = DkVtxAttribType_Unorm;
	dkCmdBufBindVtxAttribState(cmd, attribs, 3);
	const DkVtxBufferState vbs{sizeof(V), 0};
	dkCmdBufBindVtxBufferState(cmd, &vbs, 1);
	dkCmdBufBindVtxBuffer(cmd, 0, g_vtx.gpu + base, kVtxBytes);
	for (const ImDrawList *list : data->CmdLists)
	{
		const ImDrawVert *vb = list->VtxBuffer.Data;
		const ImDrawIdx *ib = list->IdxBuffer.Data;
		for (const ImDrawCmd &c : list->CmdBuffer)
		{
			if (c.UserCallback || c.ElemCount == 0)
				continue;
			if (count + c.ElemCount > maxVerts)
				break;
			const float x0 = std::max(c.ClipRect.x - data->DisplayPos.x, 0.f);
			const float y0 = std::max(c.ClipRect.y - data->DisplayPos.y, 0.f);
			const float x1 = std::min(c.ClipRect.z - data->DisplayPos.x, float(width));
			const float y1 = std::min(c.ClipRect.w - data->DisplayPos.y, float(height));
			if (x1 <= x0 || y1 <= y0)
				continue;
			for (unsigned i = 0; i < c.ElemCount; ++i)
			{
				const ImDrawVert &s = vb[c.VtxOffset + ib[c.IdxOffset + i]];
				out[count + i] = V{s.pos.x, s.pos.y, s.uv.x, s.uv.y, s.col};
			}
			const DkScissor sc{u32(x0), u32(y0), u32(x1 - x0), u32(y1 - y0)};
			dkCmdBufSetScissors(cmd, 0, &sc, 1);
			dkCmdBufDraw(cmd, DkPrimitive_Triangles, c.ElemCount, 1, count, 0);
			count += c.ElemCount;
		}
	}
	const DkScissor full{0, 0, u32(width), u32(height)};
	dkCmdBufSetScissors(cmd, 0, &full, 1);
}

int nxMenuBlocksPad(void) { return g_block.load(); }

// Las pantallas online las dibuja el juego (game/230/MM_Online.c) con su fuente y sus recuadros; solo piden el idioma.
int nxMenuEnglish(void) { return g_english ? 1 : 0; }
int nxMenuQuitRequested(void) { return g_quit.load(); }
int nxMenuAudioPaused(void) { return g_open.load(); }
int nxMenuVolume(void) { return g_set.volume; }

} // extern "C"
