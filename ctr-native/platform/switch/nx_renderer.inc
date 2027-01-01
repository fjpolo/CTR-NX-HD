// CTR-NX: renderizador deko3d. Sustituye a platform/native_renderer.c (OpenGL) con la misma interfaz
// NativeRenderer_* (include/platform/native_renderer.h). Se incluye en la unidad única de main.c (C++), después
// de native_gpu.c, así que ve activeDrawEnv/activeDispEnv como el original.
//
// Mismo modelo que el original:
//  - VRAM del PS1: espejo en la CPU (u16 1024x512) + una imagen RG8 1024x512 en la GPU. Lo que escribe la CPU sube
//    por rectángulos sucios; lo que dibuja la GPU se marca por teselas de 8x8 y solo se baja si el juego lo lee.
//  - Objetivo principal (tamaño de la pantalla del PS1) y objetivo fuera de pantalla, RGBA8 + estarcido. El bit 15
//    (STP/máscara) va en alfa. StoreFrameBuffer los empaqueta en la VRAM en la GPU.
//  - Las coordenadas son las del original con OpenGL: origen de la ventana arriba a la izquierda en deko3d equivale a
//    la fila 0 de memoria, igual que un FBO de OpenGL; los objetivos quedan "boca abajo" igual que allí.
// Diferencias propias de la Switch:
//  - Resolución interna xS (CTR_NX_SCALE en env.txt, 1-4, por defecto 2): los objetivos se dibujan a S veces el tamaño
//    del PS1 y la pantalla se compone desde el objetivo de alta resolución si es lo que se acaba de guardar.
//  - MoveImage sobre zonas dibujadas por la GPU se copia en la GPU (sin bajar la VRAM ni esperar).
//  - Órdenes en anillo de 2 ranuras con valla: la CPU prepara la imagen N+1 mientras la GPU dibuja la N.

#define NATIVE_RENDERER_LOG(fmt, ...)   Platform_Log("[CTR Renderer] " fmt, __VA_ARGS__)
#define NATIVE_RENDERER_ERROR(fmt, ...) Platform_LogError("[CTR Renderer] [%s] - " fmt, __func__, __VA_ARGS__)

#include "nx_dk_shaders.h"
#include "platform/switch/nx_display.h"
#include "platform/switch/nx_menu.h"
#include "platform/switch/nx_modern_assets.hpp"

#define NATIVE_VRAM_DIRTY_RECT_CAP 128
#define NATIVE_VRAM_TILE_SIZE      8
#define NATIVE_VRAM_TILE_COLS      (VRAM_WIDTH / NATIVE_VRAM_TILE_SIZE)
#define NATIVE_VRAM_TILE_ROWS      (VRAM_HEIGHT / NATIVE_VRAM_TILE_SIZE)
#define NATIVE_VRAM_TILE_COUNT     (NATIVE_VRAM_TILE_COLS * NATIVE_VRAM_TILE_ROWS)
#define NATIVE_VRAM_TILE_WORDS     (NATIVE_VRAM_TILE_COUNT / 32)

#define NX_TEX_VRAM  1u
#define NX_TEX_WHITE 2u

struct NativeVramState
{
	u16 cpuPixels[VRAM_WIDTH * VRAM_HEIGHT];
	RECT16 cpuDirtyRects[NATIVE_VRAM_DIRTY_RECT_CAP];
	u32 gpuNewerTiles[NATIVE_VRAM_TILE_WORDS];
	s32 cpuDirtyRectCount;
};

global_variable struct NativeVramState s_vram;

int g_windowWidth = 1280;
int g_windowHeight = 720;
int g_dbg_wireframeMode = 0;
int g_dbg_texturelessMode = 0;
int g_cfg_bilinearFiltering = 0;

namespace nxr
{

constexpr int kScreenW = 1280, kScreenH = 720;
constexpr int kSlots = 2;
constexpr u32 kCmdBytes = 2u << 20;
constexpr u32 kCmdExtraBytes = 1u << 20;
constexpr u32 kVtxBytes = 6u << 20;
constexpr u32 kUploadBytes = 3u << 20;
constexpr u32 kReadbackBytes = VRAM_WIDTH * VRAM_HEIGHT * 2;

// Descriptores de imagen
enum : u32
{
	kImgVram = 0,
	kImgMain = 1,
	kImgOff = 2,
	kImgWhite = 3,
	kImgHdAtlas = 4,
	kImgCount = 5
};
// Descriptores de muestreador
enum : u32
{
	kSmpNearest = 0,
	kSmpLinear = 1,
	kSmpCount = 2
};

enum class Tgt
{
	None,
	Main,
	Off,
	Vram,
	Screen
};

enum class Prog
{
	None,
	Psx4,
	Psx8,
	Psx16,
	Psx32,
	Blit,
	World3D
};

struct PsxParams
{
	float projection[16];
	float texelSize[4];
	s32 flags[4]; // bilineal, pasada STP, máscara, salida STP
};
static_assert(sizeof(PsxParams) == 96, "UBO PSX");

struct BlitParams
{
	float rect[4];
	float uvRect[4];
	s32 mode[4];
};
static_assert(sizeof(BlitParams) == 48, "UBO blit");

struct World3DVertex
{
	float x, y, z;
	float nx, ny, nz;
	u8 r, g, b, a;
	float u, v;
	u16 tpage, clut, flags, pad;
};
static_assert(sizeof(World3DVertex) == 44, "World3DVertex");

struct World3DUbo
{
	float viewProj[16];
	float camPos[4];
	float sunDir[4];
	float fogColor[4];
};
static_assert(sizeof(World3DUbo) == 112, "World3DUbo");

struct Slot
{
	dk::Fence fence;
	bool pending;
	dk::MemBlock cmdMem;
	dk::MemBlock extra[8];
	u32 extraSize[8];
	int extraUsed;
	dk::MemBlock vtxMem;
	u32 vtxUsed;
	dk::MemBlock upMem;
	u32 upUsed;
};

struct Target
{
	dk::MemBlock colorMem, depthMem;
	dk::Image color, depth;
	int maxW, maxH; // tamaño de las imágenes (ya multiplicado por S)
	int w, h;       // tamaño lógico (píxeles del PS1)
};

struct State
{
	bool ready;
	int scale;
	bool presentLinear;
	dk::Device device;
	dk::Queue queue;
	dk::MemBlock fbMem;
	dk::Image fbs[3];
	dk::Swapchain swapchain;
	int acquired; // imagen del swapchain adquirida (-1: ninguna)
	dk::CmdBuf cmd;
	Slot slots[kSlots];
	int slot;
	dk::MemBlock codeMem;
	dk::Shader psxV, psxF[4], quadV, blitF, world3dV, world3dF;
	dk::MemBlock world3dVtxMem, instVtxMem;
	u32 world3dVertCount;
	const void *world3dCachedMesh;
	bool modern3dQueued;
	World3DUbo modern3dUbo;
	int modern3dTargetW, modern3dTargetH;
	dk::MemBlock descMem;
	dk::MemBlock uboMem;
	dk::MemBlock vramMem, vramTmpMem, whiteMem, hdAtlasMem;
	dk::Image vram, vramTmp, white, hdAtlas;
	Target main, off;
	dk::MemBlock readMem;
	dk::MemBlock dumpMem; // modo de prueba: imagen presentada (1280x720 RGBA8)
	// Última presentación (para repetirla mientras el menú del port tiene el juego en pausa).
	bool lastPresentValid, lastPresentFromMain;
	BlitParams lastPresent;
	// estado deseado (como el de OpenGL) y aplicado
	Tgt tgt, boundTgt;
	Prog prog, boundProg;
	u32 texture;
	BlendMode blend;
	bool blendApplied;
	BlendMode boundBlend;
	int stencilPrim, boundStencil; // -1 = sin estarcido (copias)
	bool scissorOn;
	DkScissor scissor; // en píxeles del PS1 sobre el objetivo
	DkViewport viewport;
	PsxParams psx;
	bool psxDirty;
	DkGpuAddr vtxAddr;
	u32 vtxSize;
	bool vtxBound;
	// presentación
	SDL_Rect presentViewport;
	int presentAspectW, presentAspectH;
	bool storeMainValid;
	RECT16 storeMainRect;
	// estadísticas
	u32 frameDraws, frameUploads, frameReadbacks, frameGpuMoves, frameSyncs;
	u64 secondStart;
	u32 frames;
	u32 swapCount; // imágenes del juego (presentadas o no): en 30 FPS se presentan solo las pares
};

State nxg;

u32 alignUp(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

void addMoreCmdMemory(void *user, DkCmdBuf cmdbuf, size_t minReqSize);

dk::MemBlock makeBlock(u32 size, u32 flags)
{
	return dk::MemBlockMaker{nxg.device, alignUp(size, DK_MEMBLOCK_ALIGNMENT)}.setFlags(flags).create();
}

void makeImage(dk::Image &img, dk::MemBlock &mem, int w, int h, DkImageFormat fmt, u32 flags)
{
	dk::ImageLayout layout;
	dk::ImageLayoutMaker{nxg.device}.setFlags(flags).setFormat(fmt).setDimensions(u32(w), u32(h)).initialize(layout);
	mem = makeBlock(alignUp(u32(layout.getSize()), u32(layout.getAlignment())), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
	img.initialize(layout, mem, 0);
}

void loadShader(dk::Shader &shader, const u8 *code, size_t size, u32 &offset)
{
	std::memcpy((u8 *)nxg.codeMem.getCpuAddr() + offset, code, size);
	dk::ShaderMaker{nxg.codeMem, offset}.initialize(shader);
	offset = alignUp(offset + u32(size), DK_SHADER_CODE_ALIGNMENT);
}

Slot &curSlot() { return nxg.slots[nxg.slot]; }

void resetCmdMemory()
{
	Slot &s = curSlot();
	nxg.cmd.clear();
	nxg.cmd.addMemory(s.cmdMem, 0, kCmdBytes);
	s.extraUsed = 0;
	// Tras clear() hay que volver a dar los conjuntos de descriptores y el estado fijo.
	nxg.cmd.bindImageDescriptorSet(nxg.descMem.getGpuAddr(), kImgCount);
	nxg.cmd.bindSamplerDescriptorSet(nxg.descMem.getGpuAddr() + kImgCount * sizeof(DkImageDescriptor), kSmpCount);
	nxg.cmd.setBlendConst(0.25f, 0.25f, 0.25f, 0.5f);
	nxg.cmd.bindRasterizerState(dk::RasterizerState{}.setCullMode(DkFace_None));
	nxg.cmd.bindColorWriteState(dk::ColorWriteState{});
	nxg.boundTgt = Tgt::None;
	nxg.boundProg = Prog::None;
	nxg.boundStencil = -2;
	nxg.blendApplied = false;
	nxg.psxDirty = true;
	nxg.vtxBound = false;
}

void addMoreCmdMemory(void *, DkCmdBuf cmdbuf, size_t minReqSize)
{
	Slot &s = curSlot();
	const u32 size = alignUp(u32(minReqSize) > kCmdExtraBytes ? u32(minReqSize) : kCmdExtraBytes, DK_MEMBLOCK_ALIGNMENT);
	if (s.extraUsed >= 8)
	{
		Platform_LogError("[nx:dk] sin memoria de órdenes (%u KB pedidos)\n", unsigned(minReqSize / 1024));
		return;
	}
	const int i = s.extraUsed++;
	if (s.extraSize[i] < size)
	{
		if (s.extraSize[i])
			s.extra[i].destroy();
		s.extra[i] = makeBlock(size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		s.extraSize[i] = size;
		Platform_Log("[nx:dk] memoria de órdenes extra %d: %u KB\n", i, unsigned(size / 1024));
	}
	dkCmdBufAddMemory(cmdbuf, s.extra[i], 0, s.extraSize[i]);
}

// Manda lo grabado y espera a que la GPU acabe (lecturas de VRAM, anillo lleno).
void syncGpu()
{
	nxg.queue.submitCommands(nxg.cmd.finishList());
	nxg.queue.waitIdle();
	++nxg.frameSyncs;
}

DkGpuAddr allocUpload(u32 size, void **cpu)
{
	Slot &s = curSlot();
	size = alignUp(size, 64);
	if (s.upUsed + size > kUploadBytes)
	{
		syncGpu();
		s.upUsed = 0;
	}
	*cpu = (u8 *)s.upMem.getCpuAddr() + s.upUsed;
	const DkGpuAddr addr = s.upMem.getGpuAddr() + s.upUsed;
	s.upUsed += size;
	return addr;
}

dk::Image &targetImage(Tgt t)
{
	switch (t)
	{
	case Tgt::Main: return nxg.main.color;
	case Tgt::Off: return nxg.off.color;
	case Tgt::Vram: return nxg.vram;
	default: return nxg.fbs[nxg.acquired < 0 ? 0 : nxg.acquired];
	}
}

void bindTarget(Tgt t)
{
	if (nxg.boundTgt == t)
		return;
	dk::ImageView color{targetImage(t)};
	if (t == Tgt::Main)
	{
		dk::ImageView depth{nxg.main.depth};
		nxg.cmd.bindRenderTargets(&color, &depth);
	}
	else if (t == Tgt::Off)
	{
		dk::ImageView depth{nxg.off.depth};
		nxg.cmd.bindRenderTargets(&color, &depth);
	}
	else
	{
		nxg.cmd.bindRenderTargets(&color);
	}
	nxg.boundTgt = t;
}

Target *targetOf(Tgt t)
{
	return t == Tgt::Main ? &nxg.main : (t == Tgt::Off ? &nxg.off : nullptr);
}

void bindProgram(Prog p)
{
	if (nxg.boundProg == p)
		return;
	if (p == Prog::Blit)
	{
		const DkShader *shaders[] = {&nxg.quadV, &nxg.blitF};
		nxg.cmd.bindShaders(DkStageFlag_GraphicsMask, {shaders[0], shaders[1]});
		nxg.cmd.bindUniformBuffer(DkStage_Fragment, 0, nxg.uboMem.getGpuAddr() + 0x100, 0x100);
		dkCmdBufBindVtxAttribState(nxg.cmd, nullptr, 0);
		dkCmdBufBindVtxBufferState(nxg.cmd, nullptr, 0);
	}
	else
	{
		const DkShader *frag = &nxg.psxF[int(p) - int(Prog::Psx4)];
		nxg.cmd.bindShaders(DkStageFlag_GraphicsMask, {&nxg.psxV, frag});
		if (nxg.boundProg == Prog::None || nxg.boundProg == Prog::Blit)
		{
			nxg.cmd.bindUniformBuffer(DkStage_Vertex, 0, nxg.uboMem.getGpuAddr(), 0x100);
			nxg.cmd.bindUniformBuffer(DkStage_Fragment, 0, nxg.uboMem.getGpuAddr(), 0x100);
			static const DkVtxAttribState attribs[] = {
			    DkVtxAttribState{0, 0, offsetof(GrVertex, x), DkVtxAttribSize_4x16, DkVtxAttribType_Sscaled, 0},
			    DkVtxAttribState{0, 0, offsetof(GrVertex, u), DkVtxAttribSize_4x8, DkVtxAttribType_Uscaled, 0},
			    DkVtxAttribState{0, 0, offsetof(GrVertex, r), DkVtxAttribSize_4x8, DkVtxAttribType_Unorm, 0},
			    DkVtxAttribState{0, 0, offsetof(GrVertex, tcx), DkVtxAttribSize_4x8, DkVtxAttribType_Sscaled, 0},
			};
			static const DkVtxBufferState buffers[] = {DkVtxBufferState{sizeof(GrVertex), 0}};
			dkCmdBufBindVtxAttribState(nxg.cmd, attribs, 4);
			dkCmdBufBindVtxBufferState(nxg.cmd, buffers, 1);
			nxg.vtxBound = false;
		}
	}
	nxg.boundProg = p;
}

void applyBlend(BlendMode m)
{
	if (nxg.blendApplied && nxg.boundBlend == m)
		return;
	dk::ColorState cs;
	cs.setBlendEnable(0, m != BM_NONE);
	nxg.cmd.bindColorState(cs);
	if (m != BM_NONE)
	{
		dk::BlendState bs;
		bs.setAlphaBlendOp(DkBlendOp_Add).setSrcAlphaBlendFactor(DkBlendFactor_One).setDstAlphaBlendFactor(DkBlendFactor_Zero);
		switch (m)
		{
		case BM_AVERAGE:
			// El peso RGB es constante para que alfa pueda llevar el bit de máscara del PS1.
			bs.setColorBlendOp(DkBlendOp_Add).setSrcColorBlendFactor(DkBlendFactor_ConstAlpha).setDstColorBlendFactor(DkBlendFactor_InvConstAlpha);
			break;
		case BM_ADD:
			bs.setColorBlendOp(DkBlendOp_Add).setSrcColorBlendFactor(DkBlendFactor_One).setDstColorBlendFactor(DkBlendFactor_One);
			break;
		case BM_SUBTRACT:
			bs.setColorBlendOp(DkBlendOp_RevSub).setSrcColorBlendFactor(DkBlendFactor_One).setDstColorBlendFactor(DkBlendFactor_One);
			break;
		default: // BM_ADD_QUATER_SOURCE
			bs.setColorBlendOp(DkBlendOp_Add).setSrcColorBlendFactor(DkBlendFactor_ConstColor).setDstColorBlendFactor(DkBlendFactor_One);
			break;
		}
		nxg.cmd.bindBlendStates(0, bs);
	}
	nxg.boundBlend = m;
	nxg.blendApplied = true;
}

// mode: 1 = primitivas que marcan (siempre pasa, escribe 1), 0 = normal (no pisa lo marcado), -1 = sin estarcido
void applyStencil(int mode)
{
	if (nxg.boundStencil == mode)
		return;
	dk::DepthStencilState ds;
	ds.setDepthTestEnable(false).setDepthWriteEnable(false);
	if (mode < 0)
	{
		ds.setStencilTestEnable(false);
	}
	else if (mode == 1)
	{
		ds.setStencilTestEnable(true)
		    .setStencilFrontCompareOp(DkCompareOp_Always)
		    .setStencilFrontFailOp(DkStencilOp_Replace)
		    .setStencilFrontPassOp(DkStencilOp_Replace)
		    .setStencilFrontDepthFailOp(DkStencilOp_Replace)
		    .setStencilBackCompareOp(DkCompareOp_Always)
		    .setStencilBackFailOp(DkStencilOp_Replace)
		    .setStencilBackPassOp(DkStencilOp_Replace)
		    .setStencilBackDepthFailOp(DkStencilOp_Replace);
		nxg.cmd.setStencil(DkFace_FrontAndBack, 0xFF, 1, 0x10);
	}
	else
	{
		ds.setStencilTestEnable(true)
		    .setStencilFrontCompareOp(DkCompareOp_NotEqual)
		    .setStencilFrontFailOp(DkStencilOp_Replace)
		    .setStencilFrontPassOp(DkStencilOp_Keep)
		    .setStencilFrontDepthFailOp(DkStencilOp_Keep)
		    .setStencilBackCompareOp(DkCompareOp_NotEqual)
		    .setStencilBackFailOp(DkStencilOp_Replace)
		    .setStencilBackPassOp(DkStencilOp_Keep)
		    .setStencilBackDepthFailOp(DkStencilOp_Keep);
		nxg.cmd.setStencil(DkFace_FrontAndBack, 0xFF, 1, 0xFF);
	}
	nxg.cmd.bindDepthStencilState(ds);
	nxg.boundStencil = mode;
}

// Copia de pantalla completa (modo de blit_fsh.glsl) a la región vx,vy,vw,vh (píxeles de la imagen de destino).
void drawBlit(Tgt target, u32 srcImage, u32 sampler, const BlitParams &p, int vx, int vy, int vw, int vh)
{
	bindTarget(target);
	bindProgram(Prog::Blit);
	applyBlend(BM_NONE);
	applyStencil(-1);
	nxg.cmd.bindTextures(DkStage_Fragment, 0, dkMakeTextureHandle(srcImage, sampler));
	nxg.cmd.pushConstants(nxg.uboMem.getGpuAddr() + 0x100, 0x100, 0, sizeof(p), &p);
	nxg.cmd.setViewports(0, DkViewport{float(vx), float(vy), float(vw), float(vh), 0.0f, 1.0f});
	nxg.cmd.setScissors(0, DkScissor{u32(vx < 0 ? 0 : vx), u32(vy < 0 ? 0 : vy), u32(vw), u32(vh)});
	nxg.cmd.draw(DkPrimitive_TriangleStrip, 4, 1, 0, 0);
	++nxg.frameDraws;
}

void fillRect(Tgt target, int x, int y, int w, int h, float r, float gg, float b, float a)
{
	BlitParams p{};
	p.rect[0] = r;
	p.rect[1] = gg;
	p.rect[2] = b;
	p.rect[3] = a;
	p.mode[0] = 3;
	drawBlit(target, kImgWhite, kSmpNearest, p, x, y, w, h);
}

void clearStencil(Tgt t)
{
	Target *tg = targetOf(t);
	if (!tg)
		return;
	bindTarget(t);
	nxg.cmd.setScissors(0, DkScissor{0, 0, u32(tg->maxW), u32(tg->maxH)});
	nxg.cmd.clearDepthStencil(true, 1.0f, 0xFF, 0);
}

} // namespace nxr

using namespace nxr;

global_variable int s_previousOffscreenState = 0;
global_variable RECT16 s_previousOffscreen = {0, 0, 0, 0};

internal void NativeRenderer_UpdatePresentationViewport(void);
internal void NativeRenderer_SyncGpuVRAMToCPU(int x, int y, int w, int h);
internal void NativeRenderer_GpuPackTargetToVRAM(Tgt source, int x, int y, int w, int h);
internal void NativeRenderer_LoadTargetFromVRAM(Tgt t, int x, int y);

TextureID NativeRenderer_GetVRAMTexture(void) { return NX_TEX_VRAM; }
TextureID NativeRenderer_GetWhiteTexture(void) { return NX_TEX_WHITE; }

internal int NativeRenderer_GCD(int a, int b)
{
	a = a < 0 ? -a : a;
	b = b < 0 ? -b : b;
	while (b != 0)
	{
		int t = a % b;
		a = b;
		b = t;
	}
	return a;
}

// deko3d avisa aquí de sus errores. Sin este callback, un error de deko3d acaba en un fatal del sistema (pantalla de
// error y reinicio de la consola). Con él queda en runtime.log y el programa se cierra solo.
void nxDkDebug(void *, const char *context, DkResult result, const char *message)
{
	Platform_LogError("[nx:dk] %s: %s (resultado %d)\n", context ? context : "?", message ? message : "?", int(result));
	if (result != DkResult_Success)
		nxFatal("deko3d informó de un error (ver la línea [nx:dk] anterior)");
}

int NativeRenderer_InitialiseRender(char *windowName, int width, int height, int fullscreen)
{
	(void)windowName;
	(void)fullscreen;
	const int d = NativeRenderer_GCD(width, height);
	nxg.presentAspectW = d > 0 ? width / d : 4;
	nxg.presentAspectH = d > 0 ? height / d : 3;
	g_windowWidth = kScreenW;
	g_windowHeight = kScreenH;

	// Ajustes: env.txt y, encima, ajustes.ini (menú − y +).
	nxSettingsLoad();
	nxg.scale = nxSettingsActiveScale();
	nxg.presentLinear = nxSettings()->screenFilter != 0;
	g_cfg_bilinearFiltering = nxSettings()->texFilter != 0;

	// Profundidad -1..1 como OpenGL (la proyección deja z = 0); origen arriba a la izquierda = fila 0 de memoria,
	// igual que un FBO de OpenGL.
	nxPhase("deko3d: creando dispositivo");
	nxg.device = dk::DeviceMaker{}.setFlags(DkDeviceFlags_DepthMinusOneToOne | DkDeviceFlags_OriginUpperLeft).setCbDebug(nxDkDebug).create();
	nxg.queue = dk::QueueMaker{nxg.device}.setFlags(DkQueueFlags_Graphics).create();

	dk::ImageLayout fbLayout;
	dk::ImageLayoutMaker{nxg.device}
	    // Con volcados (modo de prueba) sin compresión: copyImageToBuffer la lee tal cual.
	    .setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | (nxDumpEnabled() ? 0u : DkImageFlags_HwCompression))
	    .setFormat(DkImageFormat_RGBA8_Unorm)
	    .setDimensions(kScreenW, kScreenH)
	    .initialize(fbLayout);
	const u32 fbSize = alignUp(u32(fbLayout.getSize()), u32(fbLayout.getAlignment()));
	nxg.fbMem = makeBlock(3 * fbSize, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
	DkImage const *fbImages[3];
	for (int i = 0; i < 3; ++i)
	{
		nxg.fbs[i].initialize(fbLayout, nxg.fbMem, u32(i) * fbSize);
		fbImages[i] = &nxg.fbs[i];
	}
	nxg.swapchain = dk::SwapchainMaker{nxg.device, nxDisplayWindow(), fbImages, 3}.create();
	nxg.swapchain.setSwapInterval(1);
	nxPhase("deko3d: swapchain listo");
	nxg.acquired = -1;

	nxg.cmd = dk::CmdBufMaker{nxg.device}.setCbAddMem(addMoreCmdMemory).create();
	for (Slot &s : nxg.slots)
	{
		s.cmdMem = makeBlock(kCmdBytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		s.vtxMem = makeBlock(kVtxBytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		s.upMem = makeBlock(kUploadBytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		s.pending = false;
		s.extraUsed = 0;
		std::memset(s.extraSize, 0, sizeof(s.extraSize));
		s.vtxUsed = 0;
		s.upUsed = 0;
	}
	nxg.slot = 0;
	nxg.secondStart = SDL_GetPerformanceCounter();
	NATIVE_RENDERER_LOG("deko3d listo: pantalla %dx%d, aspecto %d:%d, resolución interna x%d, filtro %s\n", kScreenW, kScreenH,
	                    nxg.presentAspectW, nxg.presentAspectH, nxg.scale, nxg.presentLinear ? "lineal" : "nearest");
	return 1;
}

internal void NativeRenderer_AcquireScreen(void);
internal void NativeRenderer_FinishScreen(void);

// Pantalla de inicio del port (logotipo, actualizaciones, JUGAR) antes de que arranque el juego: el hilo del juego
// se queda aquí presentando a 60 Hz (acquireImage espera al VSync) hasta que el jugador entra o el actualizador sale.
internal void NativeRenderer_StartScreen(void)
{
	static bool shown = false;
	if (shown)
		return;
	shown = true;
	if (!nxStartScreenBegin())
		return;
	nxPhase("pantalla de inicio");
	while (nxStartScreenPoll())
	{
		nxHeartbeat();
		NativeRenderer_AcquireScreen();
		NativeRenderer_FinishScreen();
	}
	nxPhase("fin de la pantalla de inicio");
}

int NativeRenderer_InitialisePSX(void)
{
	SDL_memset(s_vram.cpuPixels, 0, sizeof(s_vram.cpuPixels));
	s_vram.cpuDirtyRects[0].x = 0;
	s_vram.cpuDirtyRects[0].y = 0;
	s_vram.cpuDirtyRects[0].w = VRAM_WIDTH;
	s_vram.cpuDirtyRects[0].h = VRAM_HEIGHT;
	s_vram.cpuDirtyRectCount = 1;
	SDL_memset(s_vram.gpuNewerTiles, 0, sizeof(s_vram.gpuNewerTiles));

	// Shaders
	nxg.codeMem = makeBlock(256 * 1024, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
	u32 codeOffset = 0;
	loadShader(nxg.psxV, kPsxVsh, sizeof(kPsxVsh), codeOffset);
	loadShader(nxg.psxF[0], kPsxFsh4, sizeof(kPsxFsh4), codeOffset);
	loadShader(nxg.psxF[1], kPsxFsh8, sizeof(kPsxFsh8), codeOffset);
	loadShader(nxg.psxF[2], kPsxFsh16, sizeof(kPsxFsh16), codeOffset);
	loadShader(nxg.psxF[3], kPsxFsh32, sizeof(kPsxFsh32), codeOffset);
	loadShader(nxg.quadV, kQuadVsh, sizeof(kQuadVsh), codeOffset);
	loadShader(nxg.blitF, kBlitFsh, sizeof(kBlitFsh), codeOffset);
	loadShader(nxg.world3dV, kWorld3dVsh, sizeof(kWorld3dVsh), codeOffset);
	loadShader(nxg.world3dF, kWorld3dFsh, sizeof(kWorld3dFsh), codeOffset);

	// Imágenes
	const u32 rt = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
	makeImage(nxg.vram, nxg.vramMem, VRAM_WIDTH, VRAM_HEIGHT, DkImageFormat_RG8_Unorm, rt);
	makeImage(nxg.vramTmp, nxg.vramTmpMem, VRAM_WIDTH, VRAM_HEIGHT, DkImageFormat_RG8_Unorm, rt);
	makeImage(nxg.white, nxg.whiteMem, 8, 8, DkImageFormat_RGBA8_Unorm, rt);
	makeImage(nxg.hdAtlas, nxg.hdAtlasMem, 2048, 2048, DkImageFormat_RGBA8_Unorm, rt);
	nxg.main.maxW = 640 * 4;
	nxg.main.maxH = 512 * 4;
	nxg.off.maxW = 1024 * 4;
	nxg.off.maxH = 512 * 4;
	for (Target *t : {&nxg.main, &nxg.off})
	{
		makeImage(t->color, t->colorMem, t->maxW, t->maxH, DkImageFormat_RGBA8_Unorm, rt);
		makeImage(t->depth, t->depthMem, t->maxW, t->maxH, DkImageFormat_Z24S8, DkImageFlags_UsageRender);
		t->w = 0;
		t->h = 0;
	}
	nxg.readMem = makeBlock(kReadbackBytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
	nxg.uboMem = makeBlock(0x1000, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);

	// Descriptores
	nxg.descMem = makeBlock(0x1000, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
	{
		DkImageDescriptor *img = (DkImageDescriptor *)nxg.descMem.getCpuAddr();
		dk::ImageView vVram{nxg.vram}, vMain{nxg.main.color}, vOff{nxg.off.color}, vWhite{nxg.white}, vHd{nxg.hdAtlas};
		dk::ImageDescriptor *d = (dk::ImageDescriptor *)img;
		d[kImgVram].initialize(vVram);
		d[kImgMain].initialize(vMain);
		d[kImgOff].initialize(vOff);
		d[kImgWhite].initialize(vWhite);
		d[kImgHdAtlas].initialize(vHd);
		dk::SamplerDescriptor *smp = (dk::SamplerDescriptor *)(img + kImgCount);
		smp[kSmpNearest].initialize(dk::Sampler{}.setFilter(DkFilter_Nearest, DkFilter_Nearest).setWrapMode(DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge));
		smp[kSmpLinear].initialize(dk::Sampler{}.setFilter(DkFilter_Linear, DkFilter_Linear).setWrapMode(DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge));
	}

	resetCmdMemory();
	nxg.cmd.barrier(DkBarrier_None, DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader);

	// Blanco (texturas "sin textura") y VRAM a cero en la GPU.
	fillRect(Tgt::Vram, 0, 0, VRAM_WIDTH, VRAM_HEIGHT, 0.f, 0.f, 0.f, 0.f);
	{
		void *cpu;
		const DkGpuAddr addr = allocUpload(8 * 8 * 4, &cpu);
		std::memset(cpu, 0xFF, 8 * 8 * 4);
		nxg.cmd.copyBufferToImage(DkCopyBuf{addr, 0, 0}, dk::ImageView{nxg.white}, DkImageRect{0, 0, 0, 8, 8, 1});
	}
	for (Tgt t : {Tgt::Main, Tgt::Off})
	{
		Target *tg = targetOf(t);
		fillRect(t, 0, 0, tg->maxW, tg->maxH, 0.f, 0.f, 0.f, 0.f);
		clearStencil(t);
	}
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);

	nxg.tgt = Tgt::Main;
	nxg.prog = Prog::Psx16;
	nxg.texture = NX_TEX_VRAM;
	nxg.blend = BM_NONE;
	nxg.stencilPrim = 0;
	nxg.scissorOn = false;
	std::memset(&nxg.psx, 0, sizeof(nxg.psx));
	nxg.psx.projection[0] = nxg.psx.projection[5] = nxg.psx.projection[10] = nxg.psx.projection[15] = 1.f;
	nxg.psxDirty = true;
	nxg.storeMainValid = false;
	NativeRenderer_UpdatePresentationViewport();
	nxg.ready = true;
	nxPhase("deko3d: VRAM, shaders y objetivos listos");
	NATIVE_RENDERER_LOG("VRAM y objetivos listos (principal %dx%d, fuera de pantalla %dx%d)\n", nxg.main.maxW, nxg.main.maxH, nxg.off.maxW, nxg.off.maxH);
	NativeRenderer_StartScreen();
	return 1;
}

#include <algorithm>
#include <cmath>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <string>

extern "C" int NxModern3D_IsActive(void)
{
	return nxg.ready && nxSettings()->modern3d != 0;
}

extern "C" int NxModern3D_HasQueued(void)
{
	return nxg.modern3dQueued ? 1 : 0;
}

struct HdAtlasRect
{
	bool valid;
	float u0, v0, u1, v1;
};

internal std::unordered_map<uint64_t, HdAtlasRect> s_hdAtlasMap;
internal int s_hdAtlasX = 0, s_hdAtlasY = 0, s_hdAtlasRowH = 0;
internal std::vector<World3DVertex> s_instVerts;
internal std::vector<World3DVertex> s_objVerts;
internal std::unordered_set<const void *> s_emittedModelInsts;
internal const struct PushBuffer *s_modern3dPb = nullptr;

struct ModernObjModel
{
	bool valid = false;
	std::vector<nxm::ObjMeshVertex> verts;
	HdAtlasRect tex{false, 0.f, 0.f, 0.f, 0.f};
};
internal std::unordered_map<std::string, ModernObjModel> s_modelCache;
internal ModernObjModel s_kartModel;
internal ModernObjModel s_wheelModel;
internal std::unordered_map<const void *, float> s_wheelSpin;
internal std::unordered_map<const void *, std::pair<float, float>> s_kartTilt;
internal bool s_kartChecked = false;
internal bool s_modern3dInLevel = false;

internal HdAtlasRect NxModern3D_LoadPngIntoAtlas(const char *fullPath)
{
	HdAtlasRect empty{false, 0.f, 0.f, 0.f, 0.f};
	int w = 0, h = 0;
	std::vector<uint8_t> pixels;
	if (!nxm::loadRgbaImage(fullPath, w, h, pixels) || w > 512 || h > 512)
		return empty;

	if (s_hdAtlasX + w > 2048)
	{
		s_hdAtlasX = 0;
		s_hdAtlasY += s_hdAtlasRowH;
		s_hdAtlasRowH = 0;
	}
	if (s_hdAtlasY + h > 2048)
		return empty;

	const u32 bytes = (u32)(w * h * 4);
	void *cpu = nullptr;
	const DkGpuAddr addr = allocUpload(bytes, &cpu);
	if (cpu)
	{
		std::memcpy(cpu, pixels.data(), bytes);
		nxg.cmd.copyBufferToImage(DkCopyBuf{addr, 0, 0}, dk::ImageView{nxg.hdAtlas},
		                          DkImageRect{u32(s_hdAtlasX), u32(s_hdAtlasY), 0, u32(w), u32(h), 1});
		nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	}

	HdAtlasRect rect;
	rect.valid = true;
	rect.u0 = (float(s_hdAtlasX) + 0.5f) / 2048.f;
	rect.v0 = (float(s_hdAtlasY) + 0.5f) / 2048.f;
	rect.u1 = (float(s_hdAtlasX + w) - 0.5f) / 2048.f;
	rect.v1 = (float(s_hdAtlasY + h) - 0.5f) / 2048.f;
	s_hdAtlasX += w;
	if (h > s_hdAtlasRowH)
		s_hdAtlasRowH = h;
	return rect;
}

internal const ModernObjModel *NxModern3D_GetOrLoadModel(const struct Instance *inst, const struct ModelHeader *mh)
{
	char nameBuf[32] = {};
	const char *rawName = (inst && inst->model && inst->model->name[0]) ? inst->model->name : (mh ? mh->name : "");
	snprintf(nameBuf, sizeof nameBuf, "%s", rawName);
	if (!nameBuf[0])
		return nullptr;

	auto it = s_modelCache.find(nameBuf);
	if (it != s_modelCache.end())
		return it->second.valid ? &it->second : nullptr;

	ModernObjModel m;
	char objPath[256], pngPath[256];
	snprintf(objPath, sizeof objPath, CTR_NX_ROOT "/modern/models/%s.obj", nameBuf);
	if (nxm::loadObjMesh(objPath, m.verts) && !m.verts.empty())
	{
		snprintf(pngPath, sizeof pngPath, CTR_NX_ROOT "/modern/models/%s.png", nameBuf);
		m.tex = NxModern3D_LoadPngIntoAtlas(pngPath);
		m.valid = true;
		NATIVE_RENDERER_LOG("Modern 3D: loaded model %s (%zu verts, tex=%d)\n", nameBuf, m.verts.size(), m.tex.valid ? 1 : 0);
	}
	else
	{
		NATIVE_RENDERER_LOG("Modern 3D model seen: %s (mh=%s)\n", nameBuf, (mh && mh->name[0]) ? mh->name : "?");
	}
	auto [ins, _] = s_modelCache.emplace(nameBuf, std::move(m));
	return ins->second.valid ? &ins->second : nullptr;
}

internal HdAtlasRect NxModern3D_GetOrLoadHdTex(const struct TextureLayout *tl)
{
	HdAtlasRect empty{false, 0.f, 0.f, 0.f, 0.f};
	if (!tl)
		return empty;

	const u8 umin = std::min(std::min(tl->u0, tl->u1), std::min(tl->u2, tl->u3));
	const u8 vmin = std::min(std::min(tl->v0, tl->v1), std::min(tl->v2, tl->v3));
	const u8 umax = std::max(std::max(tl->u0, tl->u1), std::max(tl->u2, tl->u3));
	const u8 vmax = std::max(std::max(tl->v0, tl->v1), std::max(tl->v2, tl->v3));
	const uint64_t key = nxm::makeTexKey(tl->tpage, tl->clut, umin, vmin, umax, vmax);

	auto it = s_hdAtlasMap.find(key);
	if (it != s_hdAtlasMap.end())
		return it->second;

	char fname[96], fullPath[256];
	nxm::formatTexName(fname, sizeof fname, tl->tpage, tl->clut, umin, vmin, umax, vmax);
	snprintf(fullPath, sizeof fullPath, CTR_NX_ROOT "/modern/textures/%s", fname);

	int w = 0, h = 0;
	std::vector<uint8_t> pixels;
	if (!nxm::loadRgbaImage(fullPath, w, h, pixels) || w > 512 || h > 512)
	{
		s_hdAtlasMap[key] = empty;
		return empty;
	}

	if (s_hdAtlasX + w > 2048)
	{
		s_hdAtlasX = 0;
		s_hdAtlasY += s_hdAtlasRowH;
		s_hdAtlasRowH = 0;
	}
	if (s_hdAtlasY + h > 2048)
	{
		s_hdAtlasMap[key] = empty;
		return empty;
	}

	const u32 bytes = (u32)(w * h * 4);
	void *cpu = nullptr;
	const DkGpuAddr addr = allocUpload(bytes, &cpu);
	if (cpu)
	{
		std::memcpy(cpu, pixels.data(), bytes);
		nxg.cmd.copyBufferToImage(DkCopyBuf{addr, 0, 0}, dk::ImageView{nxg.hdAtlas},
		                          DkImageRect{u32(s_hdAtlasX), u32(s_hdAtlasY), 0, u32(w), u32(h), 1});
		nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	}

	HdAtlasRect rect;
	rect.valid = true;
	rect.u0 = (float(s_hdAtlasX) + 0.5f) / 2048.f;
	rect.v0 = (float(s_hdAtlasY) + 0.5f) / 2048.f;
	rect.u1 = (float(s_hdAtlasX + w) - 0.5f) / 2048.f;
	rect.v1 = (float(s_hdAtlasY + h) - 0.5f) / 2048.f;
	s_hdAtlasX += w;
	if (h > s_hdAtlasRowH)
		s_hdAtlasRowH = h;

	s_hdAtlasMap[key] = rect;
	NATIVE_RENDERER_LOG("Modern 3D: loaded HD texture %s (%dx%d)\n", fname, w, h);
	return rect;
}

internal void NxModern3D_BuildLevelCache(struct Level *level)
{
	if (!level || !level->ptr_mesh_info)
		return;
	struct mesh_info *mesh = level->ptr_mesh_info;
	if (!mesh->ptrQuadBlockArray || !mesh->ptrVertexArray || mesh->numQuadBlock <= 0)
		return;
	if (nxg.world3dCachedMesh == (const void *)mesh->ptrQuadBlockArray && nxg.world3dVertCount > 0)
		return;

	nxg.world3dCachedMesh = (const void *)mesh->ptrQuadBlockArray;
	nxg.world3dVertCount = 0;
	s_hdAtlasMap.clear();
	s_modelCache.clear();
	s_kartChecked = false;
	s_kartModel.valid = false;
	s_wheelModel.valid = false;
	s_wheelSpin.clear();
	s_kartTilt.clear();
	s_hdAtlasX = 0;
	s_hdAtlasY = 0;
	s_hdAtlasRowH = 0;
	nxm::ensureModernDirs();

	std::vector<World3DVertex> out;

	// Stage B: Optional custom .obj level mesh replacement (sdmc:/switch/ctr-nx/modern/models/level_<id>.obj)
	if (GAME_TRACKER)
	{
		char objPath[256];
		snprintf(objPath, sizeof objPath, CTR_NX_ROOT "/modern/models/level_%d.obj", (int)GAME_TRACKER->levelID);
		std::vector<nxm::ObjMeshVertex> objVerts;
		if (nxm::loadObjMesh(objPath, objVerts))
		{
			char objTexPath[256];
			snprintf(objTexPath, sizeof objTexPath, CTR_NX_ROOT "/modern/models/level_%d.png", (int)GAME_TRACKER->levelID);
			int tw = 0, th = 0;
			std::vector<uint8_t> tpix;
			bool hasObjTex = false;
			if (nxm::loadRgbaImage(objTexPath, tw, th, tpix) && tw <= 2048 && th <= 2048)
			{
				void *cpu = nullptr;
				const DkGpuAddr addr = allocUpload((u32)(tw * th * 4), &cpu);
				if (cpu)
				{
					std::memcpy(cpu, tpix.data(), (size_t)tw * (size_t)th * 4);
					nxg.cmd.copyBufferToImage(DkCopyBuf{addr, 0, 0}, dk::ImageView{nxg.hdAtlas},
					                          DkImageRect{0, 0, 0, u32(tw), u32(th), 1});
					nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
					hasObjTex = true;
				}
			}

			out.reserve(objVerts.size());
			for (const auto &ov : objVerts)
			{
				World3DVertex wv{};
				wv.x = ov.x; wv.y = ov.y; wv.z = ov.z;
				wv.nx = ov.nx; wv.ny = ov.ny; wv.nz = ov.nz;
				wv.r = 128; wv.g = 128; wv.b = 128; wv.a = 255;
				wv.u = hasObjTex ? (ov.u * float(tw) / 2048.f) : 0.f;
				wv.v = hasObjTex ? (ov.v * float(th) / 2048.f) : 0.f;
				wv.flags = hasObjTex ? 1u : 0u;
				wv.pad = hasObjTex ? 1u : 0u;
				out.push_back(wv);
			}
			NATIVE_RENDERER_LOG("Modern 3D: loaded custom OBJ mesh %s (%zu tris)\n", objPath, out.size() / 3);
		}
	}

	if (out.empty())
	{
	const struct QuadBlock *qbs = (const struct QuadBlock *)CTR_PTR_TO_HOST(mesh->ptrQuadBlockArray);
	const struct LevVertex *verts = (const struct LevVertex *)CTR_PTR_TO_HOST(mesh->ptrVertexArray);

	std::vector<u8> qbRenderable((size_t)mesh->numQuadBlock, 1);
	if (mesh->bspRoot && mesh->numBspNodes > 0)
	{
		std::fill(qbRenderable.begin(), qbRenderable.end(), 0);
		const struct BSP *bsps = (const struct BSP *)CTR_PTR_TO_HOST(mesh->bspRoot);
		for (int bi = 0; bi < mesh->numBspNodes; ++bi)
		{
			const struct BSP &bn = bsps[bi];
			if ((bn.flag & BSP_NODE_FLAG_LEAF) != 0 && bn.data.leaf.ptrQuadBlockArray && bn.data.leaf.numQuads > 0)
			{
				const struct QuadBlock *leafQbs = (const struct QuadBlock *)CTR_PTR_TO_HOST(bn.data.leaf.ptrQuadBlockArray);
				const ptrdiff_t baseIdx = leafQbs - qbs;
				for (int k = 0; k < bn.data.leaf.numQuads; ++k)
				{
					const ptrdiff_t qi = baseIdx + k;
					if (qi >= 0 && qi < mesh->numQuadBlock)
						qbRenderable[(size_t)qi] = 1;
				}
			}
		}
	}

	out.reserve((size_t)mesh->numQuadBlock * 24u);

	static const int kQuadIdx[4][4] = {
		{0, 4, 5, 6},
		{4, 1, 6, 7},
		{5, 6, 2, 8},
		{6, 7, 8, 3},
	};
	static const int kTriOrder[6] = {0, 1, 2, 1, 3, 2};

	for (int qi = 0; qi < mesh->numQuadBlock; ++qi)
	{
		if (!qbRenderable[(size_t)qi])
			continue;
		const struct QuadBlock &qb = qbs[qi];
		// Skip invisible trigger/kill-plane/collision-only blocks
		if ((qb.quadFlags & (QUADBLOCK_FLAG_TRIGGER | QUADBLOCK_FLAG_KILL_PLANE)) != 0)
			continue;
		// Skip editor-only bright-red invisible boundary walls (untextured only, so Dingo Canyon red rocks stay visible)
		const struct LevVertex &v0 = verts[qb.index[0]];
		if (!qb.ptr_texture_mid[0] && !qb.ptr_texture_mid[1] && !qb.ptr_texture_mid[2] && !qb.ptr_texture_mid[3] && !qb.ptr_texture_low &&
		    v0.color_hi[0] >= 220 && v0.color_hi[1] <= 15 && v0.color_hi[2] <= 15)
			continue;

		const bool isWater = (qb.terrain_type == TERRAIN_WATER);
		for (int q = 0; q < 4; ++q)
		{
			const u32 rawTex = qb.ptr_texture_mid[q] ? (u32)CTR_PTR_TO_U32(qb.ptr_texture_mid[q])
			                                         : (qb.ptr_texture_low ? (u32)CTR_PTR_TO_U32(qb.ptr_texture_low) : 0u);
			const struct TextureLayout *tl = nullptr;
			if (rawTex != 0u)
			{
				if ((rawTex & 1u) != 0u)
				{
					const struct AnimTex *at = CTR_U32_TO_PTR(const struct AnimTex *, rawTex - 1u);
					const struct IconGroup4 *ig = (at && at->ptrActiveTex) ? (const struct IconGroup4 *)CTR_PTR_TO_HOST(at->ptrActiveTex) : nullptr;
					tl = ig ? &ig->near : nullptr;
				}
				else
				{
					tl = (const struct TextureLayout *)CTR_PTR_TO_HOST(qb.ptr_texture_mid[q] ? qb.ptr_texture_mid[q] : qb.ptr_texture_low);
				}
			}

			u8 uCorners[4] = {0, 0, 0, 0};
			u8 vCorners[4] = {0, 0, 0, 0};
			if (tl)
			{
				const u8 rawU[4] = {tl->u0, tl->u1, tl->u2, tl->u3};
				const u8 rawV[4] = {tl->v0, tl->v1, tl->v2, tl->v3};
				static const u32 kRotTable[24] = {
					0x18100800u, 0x80900818u, 0x00081018u, 0x98881000u, 0x98081000u, 0x00881018u, 0x80100818u, 0x18900800u,
					0x10081898u, 0x88881810u, 0x18180810u, 0x90980888u, 0x90180888u, 0x18980810u, 0x88081810u, 0x10881898u,
					0x08181090u, 0x98981008u, 0x10101808u, 0x88901898u, 0x88101898u, 0x10901808u, 0x98181008u, 0x08981090u,
				};
				const u32 tableIdx = (qb.draw_order_low >> (8 + q * 5)) & 0x1fu;
				const u32 tw = tableIdx < 24u ? kRotTable[tableIdx] : 0x18100800u;
				const bool flipSwap = (tw & 0x00800000u) != 0u;
				for (int vi = 0; vi < 4; ++vi)
				{
					const int srcIdx = flipSwap ? (vi ^ 1) : vi;
					const int slot = 3 - (int)(((tw >> ((3 - vi) * 8)) & 0x1fu) / 8u);
					uCorners[slot] = rawU[srcIdx];
					vCorners[slot] = rawV[srcIdx];
				}
			}
			if (!tl)
				continue;
			const u16 tpage = tl ? tl->tpage : 0;
			const u16 clut = tl ? tl->clut : 0;
			const u16 mflags = (tl ? 1u : 0u) | (isWater ? 8u : 0u);
			const HdAtlasRect hd = tl ? NxModern3D_GetOrLoadHdTex(tl) : HdAtlasRect{false, 0.f, 0.f, 0.f, 0.f};

			u8 uMin = 0, vMin = 0, uMax = 1, vMax = 1;
			if (hd.valid && tl)
			{
				uMin = std::min(std::min(tl->u0, tl->u1), std::min(tl->u2, tl->u3));
				vMin = std::min(std::min(tl->v0, tl->v1), std::min(tl->v2, tl->v3));
				uMax = std::max(std::max(tl->u0, tl->u1), std::max(tl->u2, tl->u3));
				vMax = std::max(std::max(tl->v0, tl->v1), std::max(tl->v2, tl->v3));
				if (uMax <= uMin) uMax = uMin + 1;
				if (vMax <= vMin) vMax = vMin + 1;
			}

			const struct LevVertex *qv[4] = {
				&verts[qb.index[kQuadIdx[q][0]]],
				&verts[qb.index[kQuadIdx[q][1]]],
				&verts[qb.index[kQuadIdx[q][2]]],
				&verts[qb.index[kQuadIdx[q][3]]],
			};

			for (int tri = 0; tri < 2; ++tri)
			{
				const int i0 = kTriOrder[tri * 3 + 0];
				const int i1 = kTriOrder[tri * 3 + 1];
				const int i2 = kTriOrder[tri * 3 + 2];

				const float ax = float(qv[i1]->pos.x - qv[i0]->pos.x);
				const float ay = float(qv[i1]->pos.y - qv[i0]->pos.y);
				const float az = float(qv[i1]->pos.z - qv[i0]->pos.z);
				const float bx = float(qv[i2]->pos.x - qv[i0]->pos.x);
				const float by = float(qv[i2]->pos.y - qv[i0]->pos.y);
				const float bz = float(qv[i2]->pos.z - qv[i0]->pos.z);
				float nx = ay * bz - az * by;
				float ny = az * bx - ax * bz;
				float nz = ax * by - ay * bx;
				const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
				if (len > 1e-4f)
				{
					nx /= len;
					ny /= len;
					nz /= len;
				}
				else
				{
					nx = 0.f;
					ny = 1.f;
					nz = 0.f;
				}

				const int corner[3] = {i0, i1, i2};
				for (int c = 0; c < 3; ++c)
				{
					const int k = corner[c];
					World3DVertex wv{};
					wv.x = float(qv[k]->pos.x);
					wv.y = float(qv[k]->pos.y);
					wv.z = float(qv[k]->pos.z);
					wv.nx = nx;
					wv.ny = ny;
					wv.nz = nz;
					wv.r = qv[k]->color_hi[0];
					wv.g = qv[k]->color_hi[1];
					wv.b = qv[k]->color_hi[2];
					wv.a = qv[k]->color_hi[3];
					if (hd.valid)
					{
						const float tu = float(uCorners[k] - uMin) / float(uMax - uMin);
						const float tv = float(vCorners[k] - vMin) / float(vMax - vMin);
						wv.u = hd.u0 + tu * (hd.u1 - hd.u0);
						wv.v = hd.v0 + tv * (hd.v1 - hd.v0);
						wv.pad = 1;
					}
					else
					{
						wv.u = float(uCorners[k]);
						wv.v = float(vCorners[k]);
						wv.pad = 0;
					}
					wv.tpage = tpage;
					wv.clut = clut;
					wv.flags = mflags;
					out.push_back(wv);
				}
			}
		}
	}
	}

	if (out.empty())
		return;
	const u32 bytes = (u32)(out.size() * sizeof(World3DVertex));
	const u32 aligned = alignUp(bytes, DK_MEMBLOCK_ALIGNMENT);
	if (!nxg.world3dVtxMem || nxg.world3dVtxMem.getSize() < aligned)
	{
		if (nxg.world3dVtxMem)
			nxg.queue.waitIdle();
		nxg.world3dVtxMem = makeBlock(aligned, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
	}
	std::memcpy(nxg.world3dVtxMem.getCpuAddr(), out.data(), bytes);
	nxg.world3dVertCount = (u32)out.size();
	NATIVE_RENDERER_LOG("Modern 3D: cached %u vertices (%u tris) for level\n", nxg.world3dVertCount, nxg.world3dVertCount / 3);
}

extern "C" void NxModern3D_QueueLevel(struct PushBuffer *pb, struct Level *level)
{
	if (!NxModern3D_IsActive() || !pb || !level)
		return;
	NxModern3D_BuildLevelCache(level);
	if (nxg.world3dVertCount == 0)
		return;

	// Build true floating-point View * Projection from PushBuffer camera
	const float dist = pb->distanceToScreen_PREV > 0 ? float(pb->distanceToScreen_PREV) : 256.f;
	const float halfW = (nxSettings()->aspect == 1) ? (256.f * (16.f / 9.f) / (4.f / 3.f)) : 256.f;
	const float halfH = 108.f;
	const float sx = dist / halfW;
	const float sy = -(dist * (864.f / 1536.f)) / halfH;
	const float zNear = 16.f;
	const float zFar = 32768.f;
	const float a = (zFar + zNear) / (zFar - zNear);
	const float b = (-2.f * zFar * zNear) / (zFar - zNear);

	const MATRIX &V = pb->matrix_CameraTranspose;
	const float m00 = float(V.m[0][0]) / 4096.f, m01 = float(V.m[0][1]) / 4096.f, m02 = float(V.m[0][2]) / 4096.f, tx = float(V.t[0]);
	const float m10 = float(V.m[1][0]) / 4096.f, m11 = float(V.m[1][1]) / 4096.f, m12 = float(V.m[1][2]) / 4096.f, ty = float(V.t[1]);
	const float m20 = float(V.m[2][0]) / 4096.f, m21 = float(V.m[2][1]) / 4096.f, m22 = float(V.m[2][2]) / 4096.f, tz = float(V.t[2]);

	// Column-major 4x4 matrix for GLSL (u_viewProj * vec4(pos, 1.0))
	float *M = nxg.modern3dUbo.viewProj;
	M[0] = sx * m00;  M[4] = sx * m01;  M[8]  = sx * m02;  M[12] = sx * tx;
	M[1] = sy * m10;  M[5] = sy * m11;  M[9]  = sy * m12;  M[13] = sy * ty;
	M[2] = a * m20;   M[6] = a * m21;   M[10] = a * m22;   M[14] = a * tz + b;
	M[3] = m20;       M[7] = m21;       M[11] = m22;       M[15] = tz;

	nxg.modern3dUbo.camPos[0] = float(pb->pos.x);
	nxg.modern3dUbo.camPos[1] = float(pb->pos.y);
	nxg.modern3dUbo.camPos[2] = float(pb->pos.z);
	const double tSec = double(SDL_GetPerformanceCounter()) / double(SDL_GetPerformanceFrequency());
	nxg.modern3dUbo.camPos[3] = float(std::fmod(tSec, 1000.0));

	nxg.modern3dUbo.sunDir[0] = 0.45f;
	nxg.modern3dUbo.sunDir[1] = 0.82f;
	nxg.modern3dUbo.sunDir[2] = 0.35f;
	nxg.modern3dUbo.sunDir[3] = 6000.f;

	const u8 *cc = (const u8 *)&level->clearColor[0];
	nxg.modern3dUbo.fogColor[0] = float(cc[0]) / 255.f;
	nxg.modern3dUbo.fogColor[1] = float(cc[1]) / 255.f;
	nxg.modern3dUbo.fogColor[2] = float(cc[2]) / 255.f;
	nxg.modern3dUbo.fogColor[3] = 24000.f;

	nxg.modern3dQueued = true;
	s_modern3dInLevel = true;
	s_modern3dPb = pb;
}

extern "C" int NxModern3D_HasKartObj(void)
{
	return (s_modern3dInLevel && s_kartModel.valid) ? 1 : 0;
}

extern "C" void NxModern3D_EndNonLevelFrame(void)
{
	s_modern3dInLevel = false;
	s_instVerts.clear();
	s_objVerts.clear();
	s_emittedModelInsts.clear();
}

internal void NxModern3D_RefineInstances(std::vector<World3DVertex> &verts)
{
	if (verts.size() < 3)
		return;

	struct PosKey
	{
		int32_t x, y, z;
		bool operator==(const PosKey &o) const { return x == o.x && y == o.y && z == o.z; }
	};
	struct PosKeyHash
	{
		size_t operator()(const PosKey &k) const
		{
			const uint64_t h = (uint64_t)(uint32_t)k.x * 73856093ULL ^
			                   (uint64_t)(uint32_t)k.y * 19349663ULL ^
			                   (uint64_t)(uint32_t)k.z * 83492791ULL;
			return (size_t)h;
		}
	};
	struct AccumN { float x, y, z; };

	const size_t triCount = verts.size() / 3;
	std::unordered_map<PosKey, AccumN, PosKeyHash> normMap;
	normMap.reserve(verts.size());

	auto makeKey = [](const World3DVertex &v) -> PosKey {
		return PosKey{(int32_t)std::lround(v.x * 0.5f), (int32_t)std::lround(v.y * 0.5f), (int32_t)std::lround(v.z * 0.5f)};
	};

	for (size_t t = 0; t < triCount; ++t)
	{
		const World3DVertex &v0 = verts[t * 3 + 0];
		const World3DVertex &v1 = verts[t * 3 + 1];
		const World3DVertex &v2 = verts[t * 3 + 2];
		const float ex1 = v1.x - v0.x, ey1 = v1.y - v0.y, ez1 = v1.z - v0.z;
		const float ex2 = v2.x - v0.x, ey2 = v2.y - v0.y, ez2 = v2.z - v0.z;
		const float cx = ey1 * ez2 - ez1 * ey2;
		const float cy = ez1 * ex2 - ex1 * ez2;
		const float cz = ex1 * ey2 - ey1 * ex2;
		if (cx * cx + cy * cy + cz * cz < 1e-6f)
			continue;
		for (int k = 0; k < 3; ++k)
		{
			AccumN &an = normMap[makeKey(verts[t * 3 + k])];
			an.x += cx;
			an.y += cy;
			an.z += cz;
		}
	}

	for (size_t i = 0; i < verts.size(); ++i)
	{
		World3DVertex &v = verts[i];
		auto it = normMap.find(makeKey(v));
		if (it != normMap.end())
		{
			const float sx = it->second.x, sy = it->second.y, sz = it->second.z;
			const float slen = std::sqrt(sx * sx + sy * sy + sz * sz);
			if (slen > 1e-4f)
			{
				const float nx = sx / slen, ny = sy / slen, nz = sz / slen;
				if (nx * v.nx + ny * v.ny + nz * v.nz > 0.55f)
				{
					v.nx = nx;
					v.ny = ny;
					v.nz = nz;
				}
			}
		}
	}
}

extern "C" int NxModern3D_SubmitInstanceTri(const struct RenderBucketDrawContext *ctx, const struct TextureLayout *tex)
{
	if (!s_modern3dInLevel || !NxModern3D_IsActive() || !ctx || !ctx->idpp || !ctx->pb || !ctx->inst || !ctx->mh)
		return 0;
	if (ctx->pb != s_modern3dPb || (ctx->idpp->instFlags & 0x80) != 0)
		return 0;

	if (const ModernObjModel *ext = NxModern3D_GetOrLoadModel(ctx->inst, ctx->mh))
	{
		if (s_emittedModelInsts.count(ctx->inst))
			return 1;
		s_emittedModelInsts.insert(ctx->inst);

		if (!s_kartChecked)
		{
			s_kartChecked = true;
			if (nxm::loadObjMesh(CTR_NX_ROOT "/modern/models/kart.obj", s_kartModel.verts) && !s_kartModel.verts.empty())
			{
				s_kartModel.tex = NxModern3D_LoadPngIntoAtlas(CTR_NX_ROOT "/modern/models/kart.png");
				s_kartModel.valid = true;
				NATIVE_RENDERER_LOG("Modern 3D: loaded shared kart.obj (%zu verts, tex=%d)\n", s_kartModel.verts.size(), s_kartModel.tex.valid ? 1 : 0);
				if (nxm::loadObjMesh(CTR_NX_ROOT "/modern/models/kart_wheel.obj", s_wheelModel.verts) && !s_wheelModel.verts.empty())
				{
					s_wheelModel.tex = s_kartModel.tex;
					s_wheelModel.valid = true;
					NATIVE_RENDERER_LOG("Modern 3D: loaded kart_wheel.obj (%zu verts)\n", s_wheelModel.verts.size());
				}
			}
		}

		const MATRIX &M = ctx->inst->matrix;
		const float isx = float(ctx->inst->scale.x) / 4096.f;
		const float isy = float(ctx->inst->scale.y) / 4096.f;
		const float isz = float(ctx->inst->scale.z) / 4096.f;
		const float m00 = float(M.m[0][0]) / 4096.f, m01 = float(M.m[0][1]) / 4096.f, m02 = float(M.m[0][2]) / 4096.f;
		const float m10 = float(M.m[1][0]) / 4096.f, m11 = float(M.m[1][1]) / 4096.f, m12 = float(M.m[1][2]) / 4096.f;
		const float m20 = float(M.m[2][0]) / 4096.f, m21 = float(M.m[2][1]) / 4096.f, m22 = float(M.m[2][2]) / 4096.f;
		const float tx = float(M.t[0]), ty = float(M.t[1]), tz = float(M.t[2]);

		const char *mname = (ctx->inst->model && ctx->inst->model->name[0]) ? ctx->inst->model->name : ctx->mh->name;
		const bool isKartDriver = s_kartModel.valid && mname && !std::strstr(mname, "dance") && !std::strstr(mname, "select") &&
		    (std::strncmp(mname, "crash", 5) == 0 || std::strncmp(mname, "coco", 4) == 0 ||
		     std::strncmp(mname, "cortex", 6) == 0 || std::strncmp(mname, "tiny", 4) == 0 ||
		     std::strncmp(mname, "dingo", 5) == 0 || std::strncmp(mname, "polar", 5) == 0 ||
		     std::strncmp(mname, "pura", 4) == 0 || std::strncmp(mname, "ngin", 4) == 0);

		float roll = 0.f, pitch = 0.f;
		const struct Driver *drv = nullptr;
		if (isKartDriver && ctx->inst->thread && ctx->inst->thread->object &&
		    (ctx->inst->thread->modelIndex == DYNAMIC_PLAYER || ctx->inst->thread->modelIndex == DYNAMIC_ROBOT_CAR || ctx->inst->thread->modelIndex == DYNAMIC_GHOST))
		{
			drv = (const struct Driver *)ctx->inst->thread->object;
			const float driftMult = (drv->kartState == KS_DRIFTING) ? 1.35f : 1.0f;
			const float targetRoll = std::clamp(float(drv->wheelRotation) * (0.09f / 64.f) * driftMult, -0.11f, 0.11f);
			const float ys = (std::abs(drv->ySpeed) > 120) ? float(drv->ySpeed) : 0.f;
			const float targetPitch = std::clamp(-ys * 0.00010f, -0.08f, 0.08f);
			auto &tp = s_kartTilt[ctx->inst];
			tp.first += (targetRoll - tp.first) * 0.12f;
			tp.second += (targetPitch - tp.second) * 0.12f;
			roll = tp.first;
			pitch = tp.second;
		}
		const float cr = std::cos(roll), sr = std::sin(roll);
		const float cp = std::cos(pitch), sp = std::sin(pitch);

		const bool isAkuTalking = mname && std::strstr(mname, "aku") && ctx->inst->animFrame > 0;
		const float akuJawDrop = isAkuTalking ? (0.5f + 0.5f * std::sin(float(ctx->inst->animFrame) * 0.55f)) * 2.2f : 0.f;

		auto emitObj = [&](const ModernObjModel &mod, float rAmt, float pAmt) {
			const float crr = (rAmt != 0.f) ? cr : 1.f, srr = (rAmt != 0.f) ? sr : 0.f;
			const float cpp = (pAmt != 0.f) ? cp : 1.f, spp = (pAmt != 0.f) ? sp : 0.f;
			for (const auto &ov : mod.verts)
			{
				const float jawW = (&mod == ext && akuJawDrop > 0.f) ? std::clamp((9.8f - ov.y) / 2.2f, 0.f, 1.f) : 0.f;
				const float py = (ov.y - jawW * akuJawDrop) - 18.f;
				const float rx = ov.x * crr - py * srr;
				const float ry0 = ov.x * srr + py * crr;
				const float ry = ry0 * cpp - ov.z * spp + 18.f;
				const float rz = ry0 * spp + ov.z * cpp;
				const float lx = rx * isx, ly = ry * isy, lz = rz * isz;
				World3DVertex wv{};
				wv.x = m00 * lx + m01 * ly + m02 * lz + tx;
				wv.y = m10 * lx + m11 * ly + m12 * lz + ty;
				wv.z = m20 * lx + m21 * ly + m22 * lz + tz;
				const float rnx = ov.nx * crr - ov.ny * srr;
				const float rny0 = ov.nx * srr + ov.ny * crr;
				const float rny = rny0 * cpp - ov.nz * spp;
				const float rnz = rny0 * spp + ov.nz * cpp;
				float nx = m00 * rnx + m01 * rny + m02 * rnz;
				float ny = m10 * rnx + m11 * rny + m12 * rnz;
				float nz = m20 * rnx + m21 * rny + m22 * rnz;
				const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
				if (nl > 1e-4f) { nx /= nl; ny /= nl; nz /= nl; }
				wv.nx = nx; wv.ny = ny; wv.nz = nz;
				wv.r = 128; wv.g = 128; wv.b = 128; wv.a = 255;
				if (mod.tex.valid)
				{
					const float fu = ov.u - std::floor(ov.u);
					const float fv = ov.v - std::floor(ov.v);
					wv.u = mod.tex.u0 + fu * (mod.tex.u1 - mod.tex.u0);
					wv.v = mod.tex.v0 + fv * (mod.tex.v1 - mod.tex.v0);
					wv.pad = 1;
					wv.flags = 1u | 4u;
				}
				else
				{
					wv.u = 0.f; wv.v = 0.f; wv.pad = 0;
					wv.flags = 4u;
				}
				s_objVerts.push_back(wv);
			}
		};

		emitObj(*ext, roll, pitch);
		if (isKartDriver)
		{
			emitObj(s_kartModel, roll, pitch);
			if (s_wheelModel.valid)
			{
				const float dx = tx - nxg.modern3dUbo.camPos[0];
				const float dy = ty - nxg.modern3dUbo.camPos[1];
				const float dz = tz - nxg.modern3dUbo.camPos[2];
				if (dx * dx + dy * dy + dz * dz < 2200.f * 2200.f)
				{
				const float steer = drv ? float(drv->wheelRotation) * (0.42f / 64.f) : 0.f;
				float &spin = s_wheelSpin[ctx->inst];
				if (drv)
					spin += float(drv->speedApprox) * 0.00018f;
				const struct { float ax, ay, az, mx, st; } wheels[4] = {
					{ 35.86f, 22.56f,  36.62f,  1.f, steer},
					{-35.87f, 22.56f,  36.62f, -1.f, steer},
					{ 34.02f, 23.17f, -15.85f,  1.f, 0.f},
					{-34.03f, 23.17f, -15.85f, -1.f, 0.f},
				};
				const float cs = std::cos(spin), ss = std::sin(spin);
				for (int wi = 0; wi < 4; ++wi)
				{
					const float cy = std::cos(wheels[wi].st), sy = std::sin(wheels[wi].st);
					const float mx = wheels[wi].mx;
					for (const auto &ov : s_wheelModel.verts)
					{
						const float rx = ov.x * mx;
						const float ry = ov.y * cs - ov.z * ss;
						const float rz = ov.y * ss + ov.z * cs;
						const float sx = rx * cy + rz * sy + wheels[wi].ax;
						const float syy = ry + wheels[wi].ay;
						const float sz = -rx * sy + rz * cy + wheels[wi].az;
						const float lx = sx * isx, ly = syy * isy, lz = sz * isz;
						World3DVertex wv{};
						wv.x = m00 * lx + m01 * ly + m02 * lz + tx;
						wv.y = m10 * lx + m11 * ly + m12 * lz + ty;
						wv.z = m20 * lx + m21 * ly + m22 * lz + tz;
						const float rnx = ov.nx * mx;
						const float rny = ov.ny * cs - ov.nz * ss;
						const float rnz = ov.ny * ss + ov.nz * cs;
						const float lnx = rnx * cy + rnz * sy;
						const float lnz = -rnx * sy + rnz * cy;
						float nx = m00 * lnx + m01 * rny + m02 * lnz;
						float ny = m10 * lnx + m11 * rny + m12 * lnz;
						float nz = m20 * lnx + m21 * rny + m22 * lnz;
						const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
						if (nl > 1e-4f) { nx /= nl; ny /= nl; nz /= nl; }
						wv.nx = nx; wv.ny = ny; wv.nz = nz;
						wv.r = 128; wv.g = 128; wv.b = 128; wv.a = 255;
						const float fu = ov.u - std::floor(ov.u);
						const float fv = ov.v - std::floor(ov.v);
						wv.u = s_wheelModel.tex.u0 + fu * (s_wheelModel.tex.u1 - s_wheelModel.tex.u0);
						wv.v = s_wheelModel.tex.v0 + fv * (s_wheelModel.tex.v1 - s_wheelModel.tex.v0);
						wv.pad = 1;
						wv.flags = 1u | 4u;
						s_objVerts.push_back(wv);
					}
				}
				}
			}
		}
		return 1;
	}

	if (s_instVerts.size() >= 65532)
		return 1;

	// Read 3 model-space vertices from ctx->tempPacked[1..3] (tracks RTPS strips accurately, unlike MFC2 V0..V2)
	const u32 v0xy = ctx->tempPacked[1].xy, v0z = ctx->tempPacked[1].z;
	const u32 v1xy = ctx->tempPacked[2].xy, v1z = ctx->tempPacked[2].z;
	const u32 v2xy = ctx->tempPacked[3].xy, v2z = ctx->tempPacked[3].z;
	const s16 mv[3][3] = {
		{(s16)(v0xy & 0xffffu), (s16)(v0xy >> 16), (s16)(v0z & 0xffffu)},
		{(s16)(v1xy & 0xffffu), (s16)(v1xy >> 16), (s16)(v1z & 0xffffu)},
		{(s16)(v2xy & 0xffffu), (s16)(v2xy >> 16), (s16)(v2z & 0xffffu)},
	};

	// Transform model -> world space directly via mh->scale, inst->scale, and inst->matrix
	const MATRIX &M = ctx->inst->matrix;
	float turboScale = 1.0f;
	if (ctx->mh->name[0] && (strstr(ctx->mh->name, "turbo") || strstr(ctx->mh->name, "fire") || strstr(ctx->mh->name, "exhaust")))
		turboScale = 0.55f;
	const float msx = (float(ctx->mh->scale.x) / 4096.f) * turboScale;
	const float msy = (float(ctx->mh->scale.y) / 4096.f) * turboScale;
	const float msz = (float((u16)ctx->mh->scale.z) / 4096.f) * turboScale;
	const float isx = float(ctx->inst->scale.x) / 4096.f;
	const float isy = float(ctx->inst->scale.y) / 4096.f;
	const float isz = float(ctx->inst->scale.z) / 4096.f;
	float wp[3][3];
	for (int i = 0; i < 3; ++i)
	{
		const float lx = (float(mv[i][0]) * 0.25f) * msx * isx;
		const float ly = (float(mv[i][1]) * 0.25f) * msy * isy;
		const float lz = (float(mv[i][2]) * 0.25f) * msz * isz;
		wp[i][0] = (float(M.m[0][0]) * lx + float(M.m[0][1]) * ly + float(M.m[0][2]) * lz) / 4096.f + float(M.t[0]);
		wp[i][1] = (float(M.m[1][0]) * lx + float(M.m[1][1]) * ly + float(M.m[1][2]) * lz) / 4096.f + float(M.t[1]);
		wp[i][2] = (float(M.m[2][0]) * lx + float(M.m[2][1]) * ly + float(M.m[2][2]) * lz) / 4096.f + float(M.t[2]);
	}

	float nx = (wp[1][1] - wp[0][1]) * (wp[2][2] - wp[0][2]) - (wp[1][2] - wp[0][2]) * (wp[2][1] - wp[0][1]);
	float ny = (wp[1][2] - wp[0][2]) * (wp[2][0] - wp[0][0]) - (wp[1][0] - wp[0][0]) * (wp[2][2] - wp[0][2]);
	float nz = (wp[1][0] - wp[0][0]) * (wp[2][1] - wp[0][1]) - (wp[1][1] - wp[0][1]) * (wp[2][0] - wp[0][0]);
	const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
	if (len > 1e-4f) { nx /= len; ny /= len; nz /= len; }
	else { nx = 0.f; ny = 1.f; nz = 0.f; }

	const u32 cols[3] = {(u32)ctx->tempColor[1], (u32)ctx->tempColor[2], (u32)ctx->tempColor[3]};
	const u8 us[3] = {tex ? tex->u0 : (u8)0, tex ? tex->u1 : (u8)0, tex ? tex->u2 : (u8)0};
	const u8 vs[3] = {tex ? tex->v0 : (u8)0, tex ? tex->v1 : (u8)0, tex ? tex->v2 : (u8)0};
	const HdAtlasRect hd = tex ? NxModern3D_GetOrLoadHdTex(tex) : HdAtlasRect{false, 0.f, 0.f, 0.f, 0.f};
	u8 uMin = 0, vMin = 0, uMax = 1, vMax = 1;
	if (hd.valid && tex)
	{
		uMin = std::min(std::min(tex->u0, tex->u1), std::min(tex->u2, tex->u3));
		vMin = std::min(std::min(tex->v0, tex->v1), std::min(tex->v2, tex->v3));
		uMax = std::max(std::max(tex->u0, tex->u1), std::max(tex->u2, tex->u3));
		vMax = std::max(std::max(tex->v0, tex->v1), std::max(tex->v2, tex->v3));
		if (uMax <= uMin) uMax = uMin + 1;
		if (vMax <= vMin) vMax = vMin + 1;
	}

	for (int i = 0; i < 3; ++i)
	{
		World3DVertex wv{};
		wv.x = wp[i][0]; wv.y = wp[i][1]; wv.z = wp[i][2];
		wv.nx = nx; wv.ny = ny; wv.nz = nz;
		wv.r = (u8)(cols[i] & 0xffu);
		wv.g = (u8)((cols[i] >> 8) & 0xffu);
		wv.b = (u8)((cols[i] >> 16) & 0xffu);
		wv.a = 255;
		if (hd.valid)
		{
			wv.u = hd.u0 + (float(us[i] - uMin) / float(uMax - uMin)) * (hd.u1 - hd.u0);
			wv.v = hd.v0 + (float(vs[i] - vMin) / float(vMax - vMin)) * (hd.v1 - hd.v0);
			wv.pad = 1;
		}
		else
		{
			wv.u = float(us[i]);
			wv.v = float(vs[i]);
			wv.pad = 0;
		}
		wv.tpage = tex ? tex->tpage : 0;
		wv.clut = tex ? tex->clut : 0;
		wv.flags = (tex ? 1u : 0u) | 4u; // isKart/Instance specular + rim
		s_instVerts.push_back(wv);
	}
	return 1;
}

extern "C" void NxModern3D_DrawLevel(void)
{
	if (!nxg.modern3dQueued || nxg.world3dVertCount == 0 || !nxg.world3dVtxMem)
	{
		nxg.modern3dQueued = false;
		return;
	}
	nxg.modern3dQueued = false;

	NativeRenderer_UpdateVRAM();

	if (nxg.boundTgt != Tgt::Main)
	{
		const dk::ImageView color{nxg.main.color};
		const dk::ImageView depth{nxg.main.depth};
		nxg.cmd.bindRenderTargets({&color}, &depth);
		nxg.boundTgt = Tgt::Main;
	}

	const int w = nxg.main.w > 0 ? nxg.main.w : 512;
	const int h = nxg.main.h > 0 ? nxg.main.h : 216;
	const DkViewport vp{0.f, 0.f, float(w * nxg.scale), float(h * nxg.scale), 0.f, 1.f};
	nxg.cmd.setViewports(0, vp);
	const DkScissor sc{0, 0, u32(w * nxg.scale), u32(h * nxg.scale)};
	nxg.cmd.setScissors(0, sc);
	nxg.cmd.clearDepthStencil(true, 1.0f, 0xFF, 0);

	nxg.cmd.bindShaders(DkStageFlag_GraphicsMask, {&nxg.world3dV, &nxg.world3dF});

	nxg.cmd.bindUniformBuffer(DkStage_Vertex, 0, nxg.uboMem.getGpuAddr() + 0x200, 0x100);
	nxg.cmd.bindUniformBuffer(DkStage_Fragment, 0, nxg.uboMem.getGpuAddr() + 0x200, 0x100);
	nxg.cmd.pushConstants(nxg.uboMem.getGpuAddr() + 0x200, 0x100, 0, sizeof(World3DUbo), &nxg.modern3dUbo);

	nxg.cmd.bindTextures(DkStage_Fragment, 0, dkMakeTextureHandle(kImgVram, kSmpNearest));
	nxg.cmd.bindTextures(DkStage_Fragment, 1, dkMakeTextureHandle(kImgHdAtlas, kSmpLinear));

	dk::RasterizerState rs;
	rs.setCullMode(DkFace_None);
	nxg.cmd.bindRasterizerState(rs);

	dk::ColorState cs;
	cs.setBlendEnable(0, false);
	nxg.cmd.bindColorState(cs);
	dk::ColorWriteState cw;
	nxg.cmd.bindColorWriteState(cw);

	dk::DepthStencilState ds;
	ds.setDepthTestEnable(true).setDepthWriteEnable(true).setDepthCompareOp(DkCompareOp_Less);
	nxg.cmd.bindDepthStencilState(ds);

	const DkVtxAttribState attribs[5] = {
		{0, 0, offsetof(World3DVertex, x), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
		{0, 0, offsetof(World3DVertex, nx), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
		{0, 0, offsetof(World3DVertex, r), DkVtxAttribSize_4x8, DkVtxAttribType_Unorm, 0},
		{0, 0, offsetof(World3DVertex, u), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
		{0, 0, offsetof(World3DVertex, tpage), DkVtxAttribSize_4x16, DkVtxAttribType_Uscaled, 0},
	};
	nxg.cmd.bindVtxAttribState({attribs[0], attribs[1], attribs[2], attribs[3], attribs[4]});
	nxg.cmd.bindVtxBufferState({DkVtxBufferState{sizeof(World3DVertex), 0}});
	nxg.cmd.bindVtxBuffer(0, nxg.world3dVtxMem.getGpuAddr(), nxg.world3dVtxMem.getSize());

	nxg.cmd.draw(DkPrimitive_Triangles, nxg.world3dVertCount, 1, 0, 0);

	if (!s_instVerts.empty())
		NxModern3D_RefineInstances(s_instVerts);
	if (!s_objVerts.empty())
		s_instVerts.insert(s_instVerts.end(), s_objVerts.begin(), s_objVerts.end());

	if (!s_instVerts.empty())
	{
		const u32 instBytes = (u32)(s_instVerts.size() * sizeof(World3DVertex));
		const u32 instAligned = alignUp(instBytes, DK_MEMBLOCK_ALIGNMENT);
		if (!nxg.instVtxMem || nxg.instVtxMem.getSize() < instAligned)
		{
			if (nxg.instVtxMem)
				nxg.queue.waitIdle();
			nxg.instVtxMem = makeBlock(std::max(instAligned, 512u * 1024u), DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		}
		std::memcpy(nxg.instVtxMem.getCpuAddr(), s_instVerts.data(), instBytes);
		nxg.cmd.bindVtxBuffer(0, nxg.instVtxMem.getGpuAddr(), nxg.instVtxMem.getSize());
		nxg.cmd.draw(DkPrimitive_Triangles, (u32)s_instVerts.size(), 1, 0, 0);
	}

	static bool s_loggedOnce = false;
	if (!s_loggedOnce || (!s_instVerts.empty() && s_loggedOnce))
	{
		if (!s_loggedOnce)
		{
			s_loggedOnce = true;
			NATIVE_RENDERER_LOG("Modern 3D draw: verts=%u instVerts=%zu objVerts=%zu target=%dx%d scale=%d\n",
			                    nxg.world3dVertCount, s_instVerts.size(), s_objVerts.size(), w, h, nxg.scale);
		}
	}
	s_instVerts.clear();
	s_objVerts.clear();
	s_emittedModelInsts.clear();

	// Restore PSX state so subsequent 2D/UI/instance draws re-bind cleanly
	nxg.boundProg = Prog::None;
	nxg.boundTgt = Tgt::None;
	nxg.blendApplied = false;
	nxg.boundStencil = -2;
	nxg.vtxBound = false;
}

extern "C" int NxModern3D_DumpCurrentLevelTextures(void)
{
	if (!GAME_TRACKER || !GAME_TRACKER->level1 || !GAME_TRACKER->level1->ptr_mesh_info)
		return 0;
	struct mesh_info *mesh = GAME_TRACKER->level1->ptr_mesh_info;
	if (!mesh->ptrQuadBlockArray || mesh->numQuadBlock <= 0)
		return 0;

	nxm::ensureModernDirs();
	char dirPath[256];
	snprintf(dirPath, sizeof dirPath, CTR_NX_ROOT "/modern/dump/level_%d", (int)GAME_TRACKER->levelID);
	nxm::ensureDir(dirPath);

	const struct QuadBlock *qbs = (const struct QuadBlock *)CTR_PTR_TO_HOST(mesh->ptrQuadBlockArray);
	std::unordered_map<uint64_t, bool> seen;
	int dumped = 0;

	for (int qi = 0; qi < mesh->numQuadBlock; ++qi)
	{
		const struct QuadBlock &qb = qbs[qi];
		for (int q = 0; q < 4; ++q)
		{
			const u32 rawTex = qb.ptr_texture_mid[q] ? (u32)CTR_PTR_TO_U32(qb.ptr_texture_mid[q])
			                                         : (qb.ptr_texture_low ? (u32)CTR_PTR_TO_U32(qb.ptr_texture_low) : 0u);
			if (rawTex == 0u)
				continue;
			const struct TextureLayout *tl = nullptr;
			if ((rawTex & 1u) != 0u)
			{
				const CTR_P32(struct TextureLayout *) *animPtr = CTR_U32_TO_PTR(const CTR_P32(struct TextureLayout *) *, rawTex - 1u);
				tl = *animPtr ? (const struct TextureLayout *)CTR_PTR_TO_HOST(*animPtr) : nullptr;
			}
			else
			{
				tl = (const struct TextureLayout *)CTR_PTR_TO_HOST(qb.ptr_texture_mid[q] ? qb.ptr_texture_mid[q] : qb.ptr_texture_low);
			}
			if (!tl || (tl->tpage & 0xfe00u) != 0u)
				continue;

			const u8 uMin = std::min(std::min(tl->u0, tl->u1), std::min(tl->u2, tl->u3));
			const u8 vMin = std::min(std::min(tl->v0, tl->v1), std::min(tl->v2, tl->v3));
			const u8 uMax = std::max(std::max(tl->u0, tl->u1), std::max(tl->u2, tl->u3));
			const u8 vMax = std::max(std::max(tl->v0, tl->v1), std::max(tl->v2, tl->v3));
			const uint64_t key = nxm::makeTexKey(tl->tpage, tl->clut, uMin, vMin, uMax, vMax);
			if (seen.count(key))
				continue;
			seen[key] = true;

			const int w = (int)uMax - (int)uMin + 1;
			const int h = (int)vMax - (int)vMin + 1;
			if (w <= 0 || h <= 0 || w > 256 || h > 256)
				continue;

			const int bits = (tl->tpage >> 7) & 3;
			const int pageX = (tl->tpage & 15) * 64;
			const int pageY = ((tl->tpage >> 4) & 1) * 256;
			const int clutX = (tl->clut & 63) * 16;
			const int clutY = (tl->clut >> 6) & 511;

			std::vector<u8> rgba((size_t)w * (size_t)h * 4);
			for (int y = 0; y < h; ++y)
			{
				for (int x = 0; x < w; ++x)
				{
					const int tx = uMin + x;
					const int ty = vMin + y;
					u16 px = 0;
					if (bits == 0)
					{
						const int vx = (pageX + (tx >> 2)) & 1023;
						const int vy = (pageY + ty) & 511;
						const u16 word = s_vram.cpuPixels[vy * VRAM_WIDTH + vx];
						const int entry = (word >> ((tx & 3) * 4)) & 15;
						px = s_vram.cpuPixels[(clutY & 511) * VRAM_WIDTH + ((clutX + entry) & 1023)];
					}
					else if (bits == 1)
					{
						const int vx = (pageX + (tx >> 1)) & 1023;
						const int vy = (pageY + ty) & 511;
						const u16 word = s_vram.cpuPixels[vy * VRAM_WIDTH + vx];
						const int entry = (word >> ((tx & 1) * 8)) & 255;
						px = s_vram.cpuPixels[(clutY & 511) * VRAM_WIDTH + ((clutX + entry) & 1023)];
					}
					else
					{
						const int vx = (pageX + tx) & 1023;
						const int vy = (pageY + ty) & 511;
						px = s_vram.cpuPixels[vy * VRAM_WIDTH + vx];
					}
					u8 *dst = &rgba[((size_t)y * (size_t)w + (size_t)x) * 4];
					dst[0] = (u8)((px & 31) << 3);
					dst[1] = (u8)(((px >> 5) & 31) << 3);
					dst[2] = (u8)(((px >> 10) & 31) << 3);
					dst[3] = (px == 0) ? 0 : 255;
				}
			}

			char fname[96], outPath[256];
			nxm::formatTexName(fname, sizeof fname, tl->tpage, tl->clut, uMin, vMin, uMax, vMax);
			snprintf(outPath, sizeof outPath, "%s/%s", dirPath, fname);
			if (nxm::writeRgbaPng(outPath, w, h, rgba.data()))
				++dumped;
		}
	}
	NATIVE_RENDERER_LOG("Modern 3D: dumped %d textures to %s\n", dumped, dirPath);
	return dumped;
}

void NativeRenderer_Shutdown(void)
{
	if (!nxg.ready)
		return;
	nxg.queue.waitIdle();
	nxg.swapchain.destroy();
	nxg.ready = false;
}

void NativeRenderer_ResetDevice(void) { NativeRenderer_UpdatePresentationViewport(); }
void NativeRenderer_UpdateSwapIntervalState(int swapInterval) { (void)swapInterval; }
void NativeRenderer_EndGpuFrame(void) {}
void NativeRenderer_FinishGpuMeasurements(void) {}
void NativeRenderer_PushDebugLabel(const char *label) { (void)label; }
void NativeRenderer_PopDebugLabel(void) {}

internal void NativeRenderer_UpdatePresentationViewport(void)
{
	if (nxSettings()->aspect == 1)
	{
		// 16:9 estirada: toda la pantalla.
		nxg.presentViewport.x = 0;
		nxg.presentViewport.y = 0;
		nxg.presentViewport.w = g_windowWidth;
		nxg.presentViewport.h = g_windowHeight;
		return;
	}
	int vw = g_windowWidth;
	int vh = (vw * nxg.presentAspectH) / nxg.presentAspectW;
	if (vh > g_windowHeight)
	{
		vh = g_windowHeight;
		vw = (vh * nxg.presentAspectW) / nxg.presentAspectH;
	}
	nxg.presentViewport.w = vw < 1 ? 1 : vw;
	nxg.presentViewport.h = vh < 1 ? 1 : vh;
	nxg.presentViewport.x = (g_windowWidth - nxg.presentViewport.w) / 2;
	nxg.presentViewport.y = (g_windowHeight - nxg.presentViewport.h) / 2;
}

internal void NativeRenderer_EnsureTarget(Target &t, int width, int height)
{
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	if (width * nxg.scale > t.maxW)
		width = t.maxW / nxg.scale;
	if (height * nxg.scale > t.maxH)
		height = t.maxH / nxg.scale;
	t.w = width;
	t.h = height;
}

internal void NativeRenderer_BindMainRenderTarget(void)
{
	int width = activeDispEnv.disp.w;
	int height = activeDispEnv.disp.h;
	if ((width <= 0) || (height <= 0))
	{
		width = activeDrawEnv.clip.w;
		height = activeDrawEnv.clip.h;
	}
	NativeRenderer_EnsureTarget(nxg.main, width, height);
	nxg.tgt = Tgt::Main;
}

void NativeRenderer_BeginScene(void)
{
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_RENDERER_BEGIN_SCENE);
	NativeRenderer_UpdatePresentationViewport();
	NativeRenderer_BindMainRenderTarget();
	NativeRenderer_UpdateVRAM();
	if (!activeDrawEnv.isbg)
	{
		NativeRenderer_LoadTargetFromVRAM(Tgt::Main, activeDispEnv.disp.x, activeDispEnv.disp.y);
	}
	else
	{
		clearStencil(Tgt::Main);
	}
	nxg.viewport = DkViewport{0.f, 0.f, float(nxg.main.w * nxg.scale), float(nxg.main.h * nxg.scale), 0.f, 1.f};
	NativePerf_EndScope(NATIVE_PERF_BUCKET_RENDERER_BEGIN_SCENE);
}

void NativeRenderer_EndScene(void)
{
	if (s_previousOffscreenState)
	{
		NativeRenderer_SetOffscreenState(&s_previousOffscreen, 0);
	}
}

// Dibuja la región de VRAM (x, y) del tamaño del objetivo en el objetivo, boca abajo como en OpenGL.
internal void NativeRenderer_LoadTargetFromVRAM(Tgt t, int x, int y)
{
	Target *tg = targetOf(t);
	NativeRenderer_UpdateVRAM();
	BlitParams p{};
	p.rect[0] = float(x);
	p.rect[1] = float(y);
	p.rect[2] = float(tg->w);
	p.rect[3] = float(tg->h);
	p.mode[0] = 0;
	p.mode[1] = 1;
	drawBlit(t, kImgVram, kSmpNearest, p, 0, 0, tg->w * nxg.scale, tg->h * nxg.scale);
	clearStencil(t);
}

//--------------------------------------------------------------------------------------------- estado de dibujo

internal void NativeRenderer_Ortho2D(float left, float right, float bottom, float top, float znear, float zfar)
{
	const float a = 2.0f / (right - left);
	const float b = 2.0f / (top - bottom);
	const float c = 2.0f / (znear - zfar);
	const float x = (left + right) / (left - right);
	const float y = (bottom + top) / (bottom - top);
	const float z = (znear + zfar) / (znear - zfar);
	const float ortho[16] = {a, 0, 0, 0, 0, b, 0, 0, 0, 0, c, 0, x, y, z, 1};
	if (std::memcmp(nxg.psx.projection, ortho, sizeof(ortho)) != 0)
	{
		std::memcpy(nxg.psx.projection, ortho, sizeof(ortho));
		nxg.psxDirty = true;
	}
}

internal void NativeRenderer_SetScissorState(int enable) { nxg.scissorOn = enable != 0; }

void NativeRenderer_SetupClipMode(const RECT16 *rect, const DISPENV *displayEnv, int enable)
{
	if ((displayEnv->disp.w <= 0) || (displayEnv->disp.h <= 0))
	{
		NativeRenderer_SetScissorState(0);
		return;
	}
	if ((rect->w <= 0) || (rect->h <= 0))
	{
		// Las áreas de dibujo vacías no dejan pasar ningún píxel.
		NativeRenderer_SetScissorState(enable != 0);
		if (enable)
		{
			nxg.scissor = DkScissor{0, 0, 0, 0};
		}
		return;
	}
	const bool scissorOn = enable && (displayEnv->isinter || (rect->x - displayEnv->disp.x > 0 || rect->y - displayEnv->disp.y > 0 ||
	                                                          rect->w < displayEnv->disp.w || rect->h < displayEnv->disp.h));
	NativeRenderer_SetScissorState(scissorOn);
	if (!scissorOn)
	{
		return;
	}
	const float psxScreenWInv = 1.0f / (float)displayEnv->disp.w;
	const float psxScreenHInv = 1.0f / (float)displayEnv->disp.h;
	const float clipRectX = (float)(rect->x - displayEnv->disp.x) * psxScreenWInv;
	const float clipRectY = (float)(rect->y - displayEnv->disp.y) * psxScreenHInv;
	const float clipRectW = (float)(rect->w) * psxScreenWInv;
	const float clipRectH = (float)(rect->h) * psxScreenHInv;
	const float viewportW = (float)displayEnv->disp.w;
	const float viewportH = (float)displayEnv->disp.h;
	// deko3d con OriginUpperLeft + eje Y hacia arriba: la fila 0 del objetivo es la fila 0 del PS1 (no está volteado
	// como en OpenGL), así que el scissor va sin voltear. Con la fórmula de OpenGL la ventana 3D de la selección de
	// personaje se recortaba por su reflejo y solo se veía la franja inferior del kart.
	const int crx = (int)(clipRectX * viewportW);
	const int cry = (int)(clipRectY * viewportH);
	const int crw = (int)(clipRectW * viewportW);
	const int crh = (int)(clipRectH * viewportH);
	nxg.scissor = DkScissor{u32(crx < 0 ? 0 : crx), u32(cry < 0 ? 0 : cry), u32(crw < 0 ? 0 : crw), u32(crh < 0 ? 0 : crh)};
}

void NativeRenderer_SetTexture(TextureID texture, TexFormat texFormat)
{
	switch (texFormat)
	{
	case TF_4_BIT: nxg.prog = Prog::Psx4; break;
	case TF_8_BIT: nxg.prog = Prog::Psx8; break;
	case TF_16_BIT: nxg.prog = Prog::Psx16; break;
	default: nxg.prog = Prog::Psx32; break;
	}
	if (g_dbg_texturelessMode)
	{
		texture = NX_TEX_WHITE;
	}
	nxg.texture = texture == NX_TEX_VRAM ? NX_TEX_VRAM : NX_TEX_WHITE;
	const s32 bilinear = ((nxg.prog == Prog::Psx32 ? 0 : g_cfg_bilinearFiltering) ? 1 : 0) | (nxSettings()->dither ? 0 : 2);
	if (nxg.psx.flags[0] != bilinear)
	{
		nxg.psx.flags[0] = bilinear;
		nxg.psxDirty = true;
	}
	NativeRenderer_SetPSXTextureSemiTransPass(0);
}

void NativeRenderer_SetOverrideTextureSize(int width, int height)
{
	if (nxg.prog != Prog::Psx32 || width <= 0 || height <= 0)
		return;
	nxg.psx.texelSize[0] = 1.0f / (float)width;
	nxg.psx.texelSize[1] = 1.0f / (float)height;
	nxg.psxDirty = true;
}

void NativeRenderer_SetPSXTextureSemiTransPass(int pass)
{
	if (nxg.psx.flags[1] != pass)
	{
		nxg.psx.flags[1] = pass;
		nxg.psxDirty = true;
	}
}

void NativeRenderer_SetPSXTextureOutputSTP(int enabled)
{
	if (nxg.psx.flags[3] != enabled)
	{
		nxg.psx.flags[3] = enabled;
		nxg.psxDirty = true;
	}
}

void NativeRenderer_SetPSXDrawMaskSet(int maskSet)
{
	if (nxg.psx.flags[2] != maskSet)
	{
		nxg.psx.flags[2] = maskSet;
		nxg.psxDirty = true;
	}
}

void NativeRenderer_SetStencilMode(int drawPrim) { nxg.stencilPrim = drawPrim ? 1 : 0; }
void NativeRenderer_SetBlendMode(BlendMode blendMode) { nxg.blend = blendMode; }

void NativeRenderer_SetProjection(const RECT16 *drawRect, const DISPENV *displayEnv, int offscreen)
{
	if (offscreen)
	{
		NativeRenderer_Ortho2D(0, drawRect->w, drawRect->h, 0, -1.0f, 1.0f);
		return;
	}
	const int displayW = displayEnv->disp.w > 0 ? displayEnv->disp.w : 1;
	const int displayH = displayEnv->disp.h > 0 ? displayEnv->disp.h : 1;
	NativeRenderer_Ortho2D(0, displayW, displayH, 0, -1.0f, 1.0f);
}

void NativeRenderer_UpdateVertexBuffer(const GrVertex *vertices, int num_vertices)
{
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_RENDERER_VERTEX_UPLOAD);
	if ((u32)num_vertices >= MAX_VERTEX_BUFFER_SIZE)
	{
		NATIVE_RENDERER_ERROR("%s\n", "MAX_VERTEX_BUFFER_SIZE reached, expect rendering errors");
		num_vertices = MAX_VERTEX_BUFFER_SIZE;
	}
	if (num_vertices <= 0)
	{
		NativePerf_EndScope(NATIVE_PERF_BUCKET_RENDERER_VERTEX_UPLOAD);
		return;
	}
	Slot &s = curSlot();
	const u32 bytes = alignUp(u32(num_vertices) * sizeof(GrVertex), 256);
	if (s.vtxUsed + bytes > kVtxBytes)
	{
		syncGpu();
		s.vtxUsed = 0;
	}
	std::memcpy((u8 *)s.vtxMem.getCpuAddr() + s.vtxUsed, vertices, size_t(num_vertices) * sizeof(GrVertex));
	nxg.vtxAddr = s.vtxMem.getGpuAddr() + s.vtxUsed;
	nxg.vtxSize = bytes;
	nxg.vtxBound = false;
	s.vtxUsed += bytes;
	NativePerf_EndScope(NATIVE_PERF_BUCKET_RENDERER_VERTEX_UPLOAD);
}

void NativeRenderer_DrawTriangles(int start_vertex, int triangles)
{
	if (triangles <= 0 || nxg.tgt == Tgt::None)
		return;
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_RENDERER_DRAW_TRIANGLES);
	Target *tg = targetOf(nxg.tgt);
	bindTarget(nxg.tgt);
	bindProgram(nxg.prog);
	if (!nxg.vtxBound)
	{
		nxg.cmd.bindVtxBuffer(0, nxg.vtxAddr, nxg.vtxSize);
		nxg.vtxBound = true;
	}
	applyBlend(nxg.blend);
	applyStencil(nxg.stencilPrim);
	nxg.cmd.bindTextures(DkStage_Fragment, 0, dkMakeTextureHandle(nxg.texture == NX_TEX_VRAM ? kImgVram : kImgWhite, kSmpNearest));
	if (nxg.psxDirty)
	{
		nxg.cmd.pushConstants(nxg.uboMem.getGpuAddr(), 0x100, 0, sizeof(PsxParams), &nxg.psx);
		nxg.psxDirty = false;
	}
	const int s = nxg.scale;
	if (tg)
	{
		nxg.cmd.setViewports(0, DkViewport{0.f, 0.f, float(tg->w * s), float(tg->h * s), 0.f, 1.f});
		if (nxg.scissorOn)
			nxg.cmd.setScissors(0, DkScissor{nxg.scissor.x * s, nxg.scissor.y * s, nxg.scissor.width * s, nxg.scissor.height * s});
		else
			nxg.cmd.setScissors(0, DkScissor{0, 0, u32(tg->w * s), u32(tg->h * s)});
	}
	nxg.cmd.draw(DkPrimitive_Triangles, u32(triangles) * 3, 1, u32(start_vertex), 0);
	++nxg.frameDraws;
	NativePerf_EndScope(NATIVE_PERF_BUCKET_RENDERER_DRAW_TRIANGLES);
}

//--------------------------------------------------------------------------------------------- VRAM

internal u16 NativeRenderer_PackRGB24ToPSX15(u8 r, u8 g8, u8 b)
{
	return (u16)(((r >> 3) & 0x1f) | (((g8 >> 3) & 0x1f) << 5) | (((b >> 3) & 0x1f) << 10));
}

internal float NativeRenderer_PSXColorComponentFloat(u8 value)
{
	const u8 psx8 = (u8)((value >> 3) << 3);
	return (float)psx8 / 255.0f;
}

internal int NativeRenderer_ClipVRAMRect(RECT16 *out, int x, int y, int w, int h)
{
	if ((w <= 0) || (h <= 0))
		return 0;
	if (x < 0)
	{
		w += x;
		x = 0;
	}
	if (y < 0)
	{
		h += y;
		y = 0;
	}
	if (x + w > VRAM_WIDTH)
		w = VRAM_WIDTH - x;
	if (y + h > VRAM_HEIGHT)
		h = VRAM_HEIGHT - y;
	if ((w <= 0) || (h <= 0))
		return 0;
	out->x = (s16)x;
	out->y = (s16)y;
	out->w = (s16)w;
	out->h = (s16)h;
	return 1;
}

internal int NativeRenderer_DirtyRectContains(const RECT16 *outer, const RECT16 *inner)
{
	return (outer->x <= inner->x) && (outer->y <= inner->y) && (outer->x + outer->w >= inner->x + inner->w) && (outer->y + outer->h >= inner->y + inner->h);
}

internal int NativeRenderer_TryMergeDirtyRect(RECT16 *dst, const RECT16 *src)
{
	const int dstRight = dst->x + dst->w;
	const int dstBottom = dst->y + dst->h;
	const int srcRight = src->x + src->w;
	const int srcBottom = src->y + src->h;
	if ((dst->y == src->y) && (dst->h == src->h) && (src->x <= dstRight) && (dst->x <= srcRight))
	{
		const int x0 = (src->x < dst->x) ? src->x : dst->x;
		const int x1 = (srcRight > dstRight) ? srcRight : dstRight;
		dst->x = (s16)x0;
		dst->w = (s16)(x1 - x0);
		return 1;
	}
	if ((dst->x == src->x) && (dst->w == src->w) && (src->y <= dstBottom) && (dst->y <= srcBottom))
	{
		const int y0 = (src->y < dst->y) ? src->y : dst->y;
		const int y1 = (srcBottom > dstBottom) ? srcBottom : dstBottom;
		dst->y = (s16)y0;
		dst->h = (s16)(y1 - y0);
		return 1;
	}
	return 0;
}

internal void NativeRenderer_AppendCpuDirtyRect(const RECT16 *rect)
{
	for (s32 i = 0; i < s_vram.cpuDirtyRectCount; i++)
	{
		if (NativeRenderer_DirtyRectContains(&s_vram.cpuDirtyRects[i], rect))
			return;
		if (NativeRenderer_DirtyRectContains(rect, &s_vram.cpuDirtyRects[i]))
		{
			s_vram.cpuDirtyRects[i] = *rect;
			return;
		}
		if (NativeRenderer_TryMergeDirtyRect(&s_vram.cpuDirtyRects[i], rect))
			return;
	}
	if (s_vram.cpuDirtyRectCount >= NATIVE_VRAM_DIRTY_RECT_CAP)
	{
		NativeRenderer_UpdateVRAM();
	}
	if (s_vram.cpuDirtyRectCount < NATIVE_VRAM_DIRTY_RECT_CAP)
	{
		s_vram.cpuDirtyRects[s_vram.cpuDirtyRectCount] = *rect;
		s_vram.cpuDirtyRectCount++;
	}
}

internal void NativeRenderer_ClearGpuNewer(const RECT16 &rect)
{
	// Solo teselas que el rectángulo cubre enteras: las demás siguen teniendo píxeles de la GPU.
	const int tileX0 = (rect.x + NATIVE_VRAM_TILE_SIZE - 1) / NATIVE_VRAM_TILE_SIZE;
	const int tileY0 = (rect.y + NATIVE_VRAM_TILE_SIZE - 1) / NATIVE_VRAM_TILE_SIZE;
	const int tileX1 = (rect.x + rect.w) / NATIVE_VRAM_TILE_SIZE - 1;
	const int tileY1 = (rect.y + rect.h) / NATIVE_VRAM_TILE_SIZE - 1;
	for (int ty = tileY0; ty <= tileY1; ty++)
		for (int tx = tileX0; tx <= tileX1; tx++)
		{
			const int i = ty * NATIVE_VRAM_TILE_COLS + tx;
			s_vram.gpuNewerTiles[i >> 5] &= ~(1u << (i & 31));
		}
}

internal void NativeRenderer_MarkVRAMDirty(int x, int y, int w, int h)
{
	RECT16 rect;
	if (!NativeRenderer_ClipVRAMRect(&rect, x, y, w, h))
		return;
	nxg.storeMainValid = false;
	NativeRenderer_AppendCpuDirtyRect(&rect);
}

internal void NativeRenderer_MarkGpuVRAMNewer(int x, int y, int w, int h)
{
	RECT16 rect;
	if (!NativeRenderer_ClipVRAMRect(&rect, x, y, w, h))
		return;
	const int tileX0 = rect.x / NATIVE_VRAM_TILE_SIZE;
	const int tileY0 = rect.y / NATIVE_VRAM_TILE_SIZE;
	const int tileX1 = (rect.x + rect.w - 1) / NATIVE_VRAM_TILE_SIZE;
	const int tileY1 = (rect.y + rect.h - 1) / NATIVE_VRAM_TILE_SIZE;
	for (int tileY = tileY0; tileY <= tileY1; tileY++)
		for (int tileX = tileX0; tileX <= tileX1; tileX++)
		{
			const int tileIndex = tileY * NATIVE_VRAM_TILE_COLS + tileX;
			s_vram.gpuNewerTiles[tileIndex >> 5] |= 1u << (tileIndex & 31);
		}
}

internal bool NativeRenderer_AnyGpuNewer(const RECT16 &r)
{
	const int tileX0 = r.x / NATIVE_VRAM_TILE_SIZE;
	const int tileY0 = r.y / NATIVE_VRAM_TILE_SIZE;
	const int tileX1 = (r.x + r.w - 1) / NATIVE_VRAM_TILE_SIZE;
	const int tileY1 = (r.y + r.h - 1) / NATIVE_VRAM_TILE_SIZE;
	for (int tileY = tileY0; tileY <= tileY1; tileY++)
		for (int tileX = tileX0; tileX <= tileX1; tileX++)
		{
			const int tileIndex = tileY * NATIVE_VRAM_TILE_COLS + tileX;
			if (s_vram.gpuNewerTiles[tileIndex >> 5] & (1u << (tileIndex & 31)))
				return true;
		}
	return false;
}

void NativeRenderer_ClearVRAM(int x, int y, int w, int h, u8 r, u8 g8, u8 b)
{
	if (x < 0 || y < 0 || w <= 0 || h <= 0)
		return;
	u16 *dst = s_vram.cpuPixels + x + y * VRAM_WIDTH;
	const u16 color = NativeRenderer_PackRGB24ToPSX15(r, g8, b);
	if (x + w > VRAM_WIDTH)
		w = VRAM_WIDTH - x;
	if (y + h > VRAM_HEIGHT)
		h = VRAM_HEIGHT - y;
	for (int i = 0; i < h; i++)
	{
		u16 *tmp = dst;
		for (int j = 0; j < w; j++)
			*tmp++ = color;
		dst += VRAM_WIDTH;
	}
	RECT16 rect;
	if (NativeRenderer_ClipVRAMRect(&rect, x, y, w, h))
		NativeRenderer_ClearGpuNewer(rect);
	NativeRenderer_MarkVRAMDirty(x, y, w, h);
}

void NativeRenderer_Clear(int x, int y, int w, int h, u8 r, u8 g8, u8 b)
{
	if ((w <= 0) || (h <= 0) || !nxg.ready)
		return;
	int displayX = activeDispEnv.disp.x;
	int displayY = activeDispEnv.disp.y;
	int displayW = activeDispEnv.disp.w;
	int displayH = activeDispEnv.disp.h;
	if ((displayW <= 0) || (displayH <= 0))
	{
		displayX = activeDrawEnv.clip.x;
		displayY = activeDrawEnv.clip.y;
		displayW = activeDrawEnv.clip.w;
		displayH = activeDrawEnv.clip.h;
	}
	if ((displayW <= 0) || (displayH <= 0))
		return;
	const int overlapX = x > displayX ? x : displayX;
	const int overlapY = y > displayY ? y : displayY;
	const int overlapRight = (x + w) < (displayX + displayW) ? (x + w) : (displayX + displayW);
	const int overlapBottom = (y + h) < (displayY + displayH) ? (y + h) : (displayY + displayH);
	if ((overlapRight <= overlapX) || (overlapBottom <= overlapY))
		return;
	const int scissorX = overlapX - displayX;
	const int scissorY = overlapY - displayY; // sin voltear (ver NativeRenderer_SetupClipMode)
	const int scissorW = overlapRight - overlapX;
	const int scissorH = overlapBottom - overlapY;
	if (nxg.tgt != Tgt::Main && nxg.tgt != Tgt::Off)
		return;
	const int s = nxg.scale;
	fillRect(nxg.tgt, scissorX * s, scissorY * s, scissorW * s, scissorH * s, NativeRenderer_PSXColorComponentFloat(r),
	         NativeRenderer_PSXColorComponentFloat(g8), NativeRenderer_PSXColorComponentFloat(b), 0.0f);
}

void NativeRenderer_SaveVRAM(const char *outputFileName, int x, int y, int width, int height, int bReadFromFrameBuffer)
{
	(void)x;
	(void)y;
	(void)bReadFromFrameBuffer;
	NativeRenderer_SyncGpuVRAMToCPU(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
	FILE *fp = fopen(outputFileName, "wb");
	if (fp == NULL)
		return;
	u8 TGAheader[12] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	u8 header[6] = {(u8)(width % 256), (u8)(width / 256), (u8)(height % 256), (u8)(height / 256), 16, 0};
	fwrite(TGAheader, 1, 12, fp);
	fwrite(header, 1, 6, fp);
	for (int i = 0; i < VRAM_HEIGHT; i++)
		fwrite(s_vram.cpuPixels + VRAM_WIDTH * (VRAM_HEIGHT - i - 1), sizeof(u16), VRAM_WIDTH, fp);
	fclose(fp);
}

// Lo que dibujó la GPU en esa zona baja al espejo de la CPU (espera a la GPU: solo cuando el juego lee VRAM).
internal void NativeRenderer_SyncGpuVRAMToCPU(int x, int y, int w, int h)
{
	RECT16 readRect;
	if (!nxg.ready || !NativeRenderer_ClipVRAMRect(&readRect, x, y, w, h))
		return;
	if (!NativeRenderer_AnyGpuNewer(readRect))
		return;
	const int tileX0 = readRect.x / NATIVE_VRAM_TILE_SIZE;
	const int tileY0 = readRect.y / NATIVE_VRAM_TILE_SIZE;
	const int tileX1 = (readRect.x + readRect.w - 1) / NATIVE_VRAM_TILE_SIZE;
	const int tileY1 = (readRect.y + readRect.h - 1) / NATIVE_VRAM_TILE_SIZE;
	readRect.x = (s16)(tileX0 * NATIVE_VRAM_TILE_SIZE);
	readRect.y = (s16)(tileY0 * NATIVE_VRAM_TILE_SIZE);
	readRect.w = (s16)((tileX1 - tileX0 + 1) * NATIVE_VRAM_TILE_SIZE);
	readRect.h = (s16)((tileY1 - tileY0 + 1) * NATIVE_VRAM_TILE_SIZE);

	// Lo pendiente de la CPU sube antes, para respetar el orden de las órdenes del PS1.
	NativeRenderer_UpdateVRAM();
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_FRAMEBUFFER_READBACK);
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	nxg.cmd.copyImageToBuffer(dk::ImageView{nxg.vram}, DkImageRect{u32(readRect.x), u32(readRect.y), 0, u32(readRect.w), u32(readRect.h), 1},
	                        DkCopyBuf{nxg.readMem.getGpuAddr(), 0, 0});
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache);
	syncGpu();
	++nxg.frameReadbacks;
	const u16 *src = (const u16 *)nxg.readMem.getCpuAddr();
	for (int row = 0; row < readRect.h; row++)
	{
		std::memcpy(s_vram.cpuPixels + (size_t)(readRect.y + row) * VRAM_WIDTH + readRect.x, src + (size_t)row * readRect.w,
		            (size_t)readRect.w * sizeof(u16));
	}
	for (int tileY = tileY0; tileY <= tileY1; tileY++)
		for (int tileX = tileX0; tileX <= tileX1; tileX++)
		{
			const int tileIndex = tileY * NATIVE_VRAM_TILE_COLS + tileX;
			s_vram.gpuNewerTiles[tileIndex >> 5] &= ~(1u << (tileIndex & 31));
		}
	NativePerf_EndScope(NATIVE_PERF_BUCKET_FRAMEBUFFER_READBACK);
}

internal int NativeRenderer_RectEquals(const RECT16 *a, const RECT16 *b)
{
	return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h;
}

internal void NativeRenderer_FlushOffscreenToVRAM(void)
{
	if (s_previousOffscreen.w <= 0 || s_previousOffscreen.h <= 0)
		return;
	NativeRenderer_GpuPackTargetToVRAM(Tgt::Off, s_previousOffscreen.x, s_previousOffscreen.y, s_previousOffscreen.w, s_previousOffscreen.h);
}

void NativeRenderer_SetOffscreenState(const RECT16 *offscreenRect, int enable)
{
	const int sameOffscreenRect = NativeRenderer_RectEquals(&s_previousOffscreen, offscreenRect);
	if (!enable && !s_previousOffscreenState)
		return;
	if (enable && s_previousOffscreenState && sameOffscreenRect)
		return;
	if (enable)
	{
		if (s_previousOffscreenState)
			NativeRenderer_FlushOffscreenToVRAM();
		s_previousOffscreenState = 1;
		NativeRenderer_EnsureTarget(nxg.off, offscreenRect->w, offscreenRect->h);
		s_previousOffscreen = *offscreenRect;
		NativeRenderer_LoadTargetFromVRAM(Tgt::Off, offscreenRect->x, offscreenRect->y);
		nxg.tgt = Tgt::Off;
	}
	else
	{
		s_previousOffscreenState = 0;
		NativeRenderer_FlushOffscreenToVRAM();
		NativeRenderer_BindMainRenderTarget();
	}
}

// Empaqueta un objetivo RGBA en la imagen RG8 de la VRAM en la GPU (sin pasar por la CPU).
internal void NativeRenderer_GpuPackTargetToVRAM(Tgt source, int x, int y, int w, int h)
{
	Target *tg = targetOf(source);
	if (!tg || w <= 0 || h <= 0)
		return;
	NativeRenderer_UpdateVRAM();
	nxg.cmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
	BlitParams p{};
	p.uvRect[0] = 0.f;
	p.uvRect[1] = 0.f;
	p.uvRect[2] = float(tg->w * nxg.scale) / float(tg->maxW);
	p.uvRect[3] = float(tg->h * nxg.scale) / float(tg->maxH);
	p.mode[0] = 1;
	p.mode[1] = 1;
	drawBlit(Tgt::Vram, source == Tgt::Main ? kImgMain : kImgOff, kSmpNearest, p, x, y, w, h);
	nxg.cmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
	NativeRenderer_MarkGpuVRAMNewer(x, y, w, h);
}

void NativeRenderer_StoreFrameBuffer(int x, int y, int w, int h)
{
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_FRAMEBUFFER_STORE);
	NativeRenderer_GpuPackTargetToVRAM(Tgt::Main, x, y, w, h);
	nxg.storeMainValid = true;
	nxg.storeMainRect.x = (s16)x;
	nxg.storeMainRect.y = (s16)y;
	nxg.storeMainRect.w = (s16)w;
	nxg.storeMainRect.h = (s16)h;
	NativePerf_EndScope(NATIVE_PERF_BUCKET_FRAMEBUFFER_STORE);
}

// MoveImage dentro de la VRAM: si el origen tiene píxeles de la GPU, la copia se hace en la GPU (con una imagen
// intermedia: origen y destino pueden solaparse) y el destino queda marcado como de la GPU. Así no hay que bajar
// la VRAM ni esperar a la GPU.
internal bool NativeRenderer_GpuMoveVRAM(int x, int y, int w, int h, int dstX, int dstY)
{
	RECT16 src, dst;
	if (!NativeRenderer_ClipVRAMRect(&src, x, y, w, h) || !NativeRenderer_ClipVRAMRect(&dst, dstX, dstY, w, h))
		return true;
	if (src.w != w || src.h != h || dst.w != w || dst.h != h)
		return false; // recortes raros: camino de la CPU
	if (!NativeRenderer_AnyGpuNewer(src))
		return false;
	NativeRenderer_UpdateVRAM();
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image);
	const DkImageRect r{u32(x), u32(y), 0, u32(w), u32(h), 1};
	nxg.cmd.copyImage(dk::ImageView{nxg.vram}, r, dk::ImageView{nxg.vramTmp}, r);
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image);
	nxg.cmd.copyImage(dk::ImageView{nxg.vramTmp}, r, dk::ImageView{nxg.vram}, DkImageRect{u32(dstX), u32(dstY), 0, u32(w), u32(h), 1});
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	NativeRenderer_MarkGpuVRAMNewer(dstX, dstY, w, h);
	nxg.storeMainValid = false;
	++nxg.frameGpuMoves;
	return true;
}

void NativeRenderer_CopyVRAM(u16 *src, int x, int y, int w, int h, int dst_x, int dst_y)
{
	int stride = w;
	if (!src)
	{
		if (nxg.ready && NativeRenderer_GpuMoveVRAM(x, y, w, h, dst_x, dst_y))
			return;
		NativeRenderer_SyncGpuVRAMToCPU(x, y, w, h);
		src = s_vram.cpuPixels;
		stride = VRAM_WIDTH;
	}
	src += x + y * stride;
	u16 *dst = s_vram.cpuPixels + dst_x + dst_y * VRAM_WIDTH;
	for (int i = 0; i < h; i++)
	{
		(std::memmove)(dst, src, w * sizeof(u16));
		dst += VRAM_WIDTH;
		src += stride;
	}
	RECT16 rect;
	if (NativeRenderer_ClipVRAMRect(&rect, dst_x, dst_y, w, h))
		NativeRenderer_ClearGpuNewer(rect);
	NativeRenderer_MarkVRAMDirty(dst_x, dst_y, w, h);
}

void NativeRenderer_ReadVRAM(u16 *dst, int x, int y, int dst_w, int dst_h)
{
	NativeRenderer_SyncGpuVRAMToCPU(x, y, dst_w, dst_h);
	u16 *src = s_vram.cpuPixels + x + VRAM_WIDTH * y;
	for (int i = 0; i < dst_h; i++)
	{
		std::memcpy(dst, src, dst_w * sizeof(u16));
		dst += dst_w;
		src += VRAM_WIDTH;
	}
}

int NativeRenderer_GetVRAMStateSize(void) { return (int)sizeof(s_vram.cpuPixels); }

int NativeRenderer_CaptureVRAMState(void *dst, int dstSize)
{
	if ((dst == NULL) || (dstSize < (int)sizeof(s_vram.cpuPixels)))
		return 0;
	NativeRenderer_SyncGpuVRAMToCPU(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
	std::memcpy(dst, s_vram.cpuPixels, sizeof(s_vram.cpuPixels));
	return 1;
}

int NativeRenderer_RestoreVRAMState(const void *src, int srcSize)
{
	local_persist const RECT16 zeroRect = {0, 0, 0, 0};
	if ((src == NULL) || (srcSize < (int)sizeof(s_vram.cpuPixels)))
		return 0;
	std::memcpy(s_vram.cpuPixels, src, sizeof(s_vram.cpuPixels));
	s_vram.cpuDirtyRectCount = 0;
	SDL_memset(s_vram.gpuNewerTiles, 0, sizeof(s_vram.gpuNewerTiles));
	NativeRenderer_MarkVRAMDirty(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
	nxg.main.w = nxg.main.h = 0;
	nxg.off.w = nxg.off.h = 0;
	s_previousOffscreen = zeroRect;
	s_previousOffscreenState = 0;
	return 1;
}

// Sube los rectángulos que escribió la CPU (LoadImage, MoveImage, ClearImage, vídeos) a la imagen de la VRAM.
void NativeRenderer_UpdateVRAM(void)
{
	if (s_vram.cpuDirtyRectCount == 0 || !nxg.ready)
		return;
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_RENDERER_UPDATE_VRAM);
	const s32 rectCount = s_vram.cpuDirtyRectCount;
	s_vram.cpuDirtyRectCount = 0;
	nxg.cmd.barrier(DkBarrier_Full, 0);
	for (s32 i = 0; i < rectCount; i++)
	{
		const RECT16 r = s_vram.cpuDirtyRects[i];
		void *cpu;
		const u32 rowBytes = u32(r.w) * 2u;
		const DkGpuAddr addr = allocUpload(rowBytes * u32(r.h), &cpu);
		u8 *dst = (u8 *)cpu;
		for (int row = 0; row < r.h; row++)
		{
			std::memcpy(dst + (size_t)row * rowBytes, s_vram.cpuPixels + (size_t)(r.y + row) * VRAM_WIDTH + r.x, rowBytes);
		}
		nxg.cmd.copyBufferToImage(DkCopyBuf{addr, 0, 0}, dk::ImageView{nxg.vram}, DkImageRect{u32(r.x), u32(r.y), 0, u32(r.w), u32(r.h), 1});
		++nxg.frameUploads;
	}
	nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	NativePerf_EndScope(NATIVE_PERF_BUCKET_RENDERER_UPDATE_VRAM);
}

//--------------------------------------------------------------------------------------------- presentación

// 30 FPS (menú del port): se presenta 1 de cada 2 imágenes del juego. Con el menú abierto no se salta nada.
internal bool NativeRenderer_SkipThisPresent(void)
{
	return nxSettings()->fpsTarget == 30 && (nxg.swapCount & 1u) != 0 && !nxMenuIsOpen() && nxg.acquired < 0;
}

internal void NativeRenderer_FinishScreen(void);

// Envía el trabajo de una imagen que no se presenta y pasa a la siguiente ranura (como FinishScreen, sin pantalla).
internal void NativeRenderer_FinishOffFrame(void)
{
	Slot &s = curSlot();
	nxg.queue.submitCommands(nxg.cmd.finishList());
	nxg.queue.signalFence(s.fence, false);
	dkQueueFlush(nxg.queue);
	s.pending = true;
	nxg.slot = (nxg.slot + 1) % kSlots;
	Slot &n = curSlot();
	if (n.pending)
	{
		n.fence.wait();
		n.pending = false;
	}
	n.vtxUsed = 0;
	n.upUsed = 0;
	resetCmdMemory();
	nxg.storeMainValid = false;
}

internal void NativeRenderer_AcquireScreen(void)
{
	if (nxg.acquired >= 0)
		return;
	nxg.acquired = nxg.queue.acquireImage(nxg.swapchain);
	nxg.boundTgt = Tgt::None; // la imagen del swapchain cambió
	fillRect(Tgt::Screen, 0, 0, kScreenW, kScreenH, 0.f, 0.f, 0.f, 1.f);
}

void NativeRenderer_PresentVRAMRect(int displayX, int displayY, int displayW, int displayH)
{
	if (displayW <= 0 || displayH <= 0 || !nxg.ready)
		return;
	NativeRenderer_UpdateVRAM();
	if (NativeRenderer_SkipThisPresent())
		return; // 30 FPS: esta imagen no se lleva a la pantalla
	NativeRenderer_AcquireScreen();
	nxg.cmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
	BlitParams p{};
	const SDL_Rect &v = nxg.presentViewport;
	const RECT16 want = {(s16)displayX, (s16)displayY, (s16)displayW, (s16)displayH};
	if (nxg.storeMainValid && NativeRenderer_RectEquals(&want, &nxg.storeMainRect) && nxg.main.w == displayW && nxg.main.h == displayH)
	{
		// Lo que se acaba de guardar es el objetivo principal: se compone desde él (resolución interna xS).
		p.uvRect[0] = 0.f;
		p.uvRect[1] = 0.f;
		p.uvRect[2] = float(nxg.main.w * nxg.scale) / float(nxg.main.maxW);
		p.uvRect[3] = float(nxg.main.h * nxg.scale) / float(nxg.main.maxH);
		p.mode[0] = 2;
		p.mode[1] = 1;
		p.mode[2] = nxSettings()->screenFilter;
		drawBlit(Tgt::Screen, kImgMain, nxg.presentLinear ? kSmpLinear : kSmpNearest, p, v.x, v.y, v.w, v.h);
		nxg.lastPresentFromMain = true;
	}
	else
	{
		p.rect[0] = float(displayX);
		p.rect[1] = float(displayY);
		p.rect[2] = float(displayW);
		p.rect[3] = float(displayH);
		p.mode[0] = 0;
		p.mode[1] = 1; // como todas las copias: v_pos.y = 0 cae en la última fila (sin esto, la intro salía boca abajo)
		p.mode[2] = nxg.presentLinear ? 1 : 0;
		drawBlit(Tgt::Screen, kImgVram, kSmpNearest, p, v.x, v.y, v.w, v.h);
		nxg.lastPresentFromMain = false;
	}
	nxg.lastPresent = p;
	nxg.lastPresentValid = true;
}

void NativeRenderer_PresentVRAMDisplay(void)
{
	NativeRenderer_PresentVRAMRect(activeDispEnv.disp.x, activeDispEnv.disp.y, activeDispEnv.disp.w, activeDispEnv.disp.h);
}

// Termina la imagen del swapchain: menú del port encima, volcado (modo de prueba), envío, presentación y siguiente
// ranura (espera a que la GPU haya acabado la imagen que la usó, la de hace 2).
internal void NativeRenderer_FinishScreen(void)
{
	Slot &s = curSlot();
	nxg.cmd.barrier(DkBarrier_Fragments, 0);
	{
		dk::ImageView fbView{nxg.fbs[nxg.acquired]};
		nxMenuRecord(nxg.device, nxg.queue, nxg.cmd, &fbView, kScreenW, kScreenH, unsigned(nxg.slot));
		nxg.cmd.barrier(DkBarrier_Fragments, 0);
	}
	const bool dumpNow = nxDumpDue() != 0;
	if (dumpNow)
	{
		if (!nxg.dumpMem)
			nxg.dumpMem = makeBlock(u32(kScreenW) * u32(kScreenH) * 4u, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
		nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
		nxg.cmd.copyImageToBuffer(dk::ImageView{nxg.fbs[nxg.acquired]}, DkImageRect{0, 0, 0, u32(kScreenW), u32(kScreenH), 1},
		                          DkCopyBuf{nxg.dumpMem.getGpuAddr(), 0, 0});
		nxg.cmd.copyImageToBuffer(dk::ImageView{nxg.vram}, DkImageRect{0, 0, 0, VRAM_WIDTH, VRAM_HEIGHT, 1}, DkCopyBuf{nxg.readMem.getGpuAddr(), 0, 0});
		nxg.cmd.barrier(DkBarrier_Full, DkInvalidateFlags_L2Cache);
	}
	nxg.queue.submitCommands(nxg.cmd.finishList());
	if (dumpNow)
	{
		nxg.queue.waitIdle();
		nxDumpWrite((const u8 *)nxg.dumpMem.getCpuAddr(), kScreenW, kScreenH, (const u8 *)nxg.readMem.getCpuAddr());
	}
	nxg.queue.presentImage(nxg.swapchain, nxg.acquired);
	nxg.acquired = -1;
	nxg.queue.signalFence(s.fence, false);
	dkQueueFlush(nxg.queue);
	s.pending = true;

	nxg.slot = (nxg.slot + 1) % kSlots;
	Slot &n = curSlot();
	if (n.pending)
	{
		n.fence.wait();
		n.pending = false;
	}
	n.vtxUsed = 0;
	n.upUsed = 0;
	resetCmdMemory();
	nxg.storeMainValid = false;
}

// Ajustes del menú que se aplican en caliente.
internal void NativeRenderer_ApplyMenuSettings(void)
{
	if (nxSettings()->scale != nxg.scale)
	{
		nxg.scale = nxSettings()->scale;
		nxg.storeMainValid = false;
	}
	nxg.presentLinear = nxSettings()->screenFilter != 0;
	g_cfg_bilinearFiltering = nxSettings()->texFilter != 0;
	NativeRenderer_UpdatePresentationViewport();
}

// Menú del port abierto: el hilo del juego se queda aquí (juego en pausa) y se vuelve a presentar la última imagen
// del juego con el menú encima, a 60 Hz (acquireImage espera al VSync), hasta que se cierre.
internal void NativeRenderer_MenuPause(void)
{
	Platform_Log("[nx:menú] juego en pausa\n");
	while (nxMenuIsOpen())
	{
		nxHeartbeat();
		if (nxMenuPoll())
			NativeRenderer_ApplyMenuSettings();
		NativeRenderer_AcquireScreen();
		if (nxg.lastPresentValid)
		{
			nxg.cmd.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
			BlitParams p = nxg.lastPresent;
			const SDL_Rect &v = nxg.presentViewport;
			if (nxg.lastPresentFromMain)
				drawBlit(Tgt::Screen, kImgMain, nxg.presentLinear ? kSmpLinear : kSmpNearest, p, v.x, v.y, v.w, v.h);
			else
			{
				p.mode[2] = nxg.presentLinear ? 1 : 0;
				drawBlit(Tgt::Screen, kImgVram, kSmpNearest, p, v.x, v.y, v.w, v.h);
			}
		}
		NativeRenderer_FinishScreen();
	}
	NativeRenderer_ApplyMenuSettings();
	Platform_Log("[nx:menú] sigue el juego\n");
}

void NativeRenderer_SwapWindow(void)
{
	if (!nxg.ready)
		return;
	NativePerf_BeginScope(NATIVE_PERF_BUCKET_SWAP_WINDOW);
	if (NativeRenderer_SkipThisPresent())
	{
		// 30 FPS: el trabajo de la imagen se envía a la GPU (la VRAM sigue al día) pero no se presenta; el ritmo lo
		// marca el reloj de VBlank del juego (60 Hz), así que la lógica no se ralentiza.
		nxMenuFrame(0);
		NativeRenderer_FinishOffFrame();
		++nxg.swapCount;
		if (nxMenuIsOpen())
			NativeRenderer_MenuPause();
		NativePerf_EndScope(NATIVE_PERF_BUCKET_SWAP_WINDOW);
		return;
	}
	++nxg.swapCount;
	NativeRenderer_AcquireScreen();
	nxMenuFrame(1);
	NativeRenderer_FinishScreen();

	++nxg.frames;
	const u64 now = SDL_GetPerformanceCounter();
	const u64 freq = SDL_GetPerformanceFrequency();
	if (now - nxg.secondStart >= 5 * freq)
	{
		const double secs = double(now - nxg.secondStart) / double(freq);
		Platform_Log("[nx:video] %.1f img/s | por imagen: %u dibujos, %u subidas, %u lecturas, %u copias GPU, %u esperas\n",
		             double(nxg.frames) / secs, nxg.frames ? nxg.frameDraws / nxg.frames : 0, nxg.frames ? nxg.frameUploads / nxg.frames : 0,
		             nxg.frameReadbacks, nxg.frameGpuMoves, nxg.frameSyncs);
		nxg.frames = nxg.frameDraws = nxg.frameUploads = nxg.frameReadbacks = nxg.frameGpuMoves = nxg.frameSyncs = 0;
		nxg.secondStart = now;
	}
	nxPerfFrame();
	static bool firstFrame = true;
	if (firstFrame)
	{
		firstFrame = false;
		nxPhase("primera imagen presentada");
	}
	if (nxMenuIsOpen())
		NativeRenderer_MenuPause();
	NativePerf_EndScope(NATIVE_PERF_BUCKET_SWAP_WINDOW);
}
