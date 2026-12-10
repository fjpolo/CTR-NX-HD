#ifndef MACROS_H
#define MACROS_H

#include <ctr_types.h>

#if defined(CTR_NATIVE)
#include <stdbool.h>
#include <stddef.h>
#else
typedef unsigned int size_t;
#define NULL                   ((void *)0)
#define false                  0
#define true                   1
#define offsetof(type, member) ((size_t)&(((type *)0)->member))
#endif

#define CTR_JOIN_IMPL(a, b) a##b
#define CTR_JOIN(a, b)      CTR_JOIN_IMPL(a, b)

// CTR-NX: modo 60 imágenes por segundo (porte de USE_60FPS de CTR-ModSDK). La lógica del juego corre una vez por
// VBlank en vez de cada dos; los contadores que avanzan por imagen se duplican (FPS_DOUBLE) y los pasos por imagen
// se reducen a la mitad (FPS_HALF). Lo que ya usa elapsedTimeMS no cambia.
#if defined(CTR_60FPS)
#define FPS_DOUBLE(x)     ((x) * 2)
#define FPS_HALF(x)       ((x) / 2)
#define FPS_LEFTSHIFT(x)  ((x) - 1)
#define FPS_RIGHTSHIFT(x) ((x) + 1)
// Emisores que sueltan muchas partículas en la misma imagen (ráfagas) las crean en cualquier imagen; el resto solo
// en imágenes alternas (porte de NewParticleInit / UnusedPadding1 de ModSDK).
extern int g_fps60ParticleAnyFrame;
#define FPS60_PARTICLES_ANY_FRAME(on) (g_fps60ParticleAnyFrame = (on))
// Pasos que a 30 FPS se dan cada imagen y a 60 solo en las impares (amortiguamientos exponenciales, etc.)
#define FPS60_ODD_FRAME ((GAME_TRACKER->timer & 1) != 0)
#else
#define FPS_DOUBLE(x)     (x)
#define FPS_HALF(x)       (x)
#define FPS_LEFTSHIFT(x)  (x)
#define FPS_RIGHTSHIFT(x) (x)
#define FPS60_PARTICLES_ANY_FRAME(on) ((void)0)
#define FPS60_ODD_FRAME 1
#endif

#if defined(__GNUC__) && (__GNUC__ < 3)
#define CTR_STATIC_ASSERT(expr)
#elif defined(__cplusplus)
#define CTR_STATIC_ASSERT(expr) static_assert((expr), #expr)
#elif defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
#define CTR_STATIC_ASSERT(expr) _Static_assert((expr), #expr)
#else
#define CTR_STATIC_ASSERT(expr) extern char CTR_JOIN(ctr_static_assert_, __LINE__)[(expr) ? 1 : -1]
#endif

CTR_STATIC_ASSERT(sizeof(u8) == 1);
CTR_STATIC_ASSERT(sizeof(s8) == 1);
CTR_STATIC_ASSERT(sizeof(u16) == 2);
CTR_STATIC_ASSERT(sizeof(s16) == 2);
CTR_STATIC_ASSERT(sizeof(u32) == 4);
CTR_STATIC_ASSERT(sizeof(s32) == 4);
CTR_STATIC_ASSERT(sizeof(u64) == 8);
CTR_STATIC_ASSERT(sizeof(s64) == 8);
#if !defined(CTR_NATIVE_LP64)
CTR_STATIC_ASSERT(sizeof(void *) == 4);
#endif

#define SCREEN_HEIGHT                            216
#define FPS                                      30
#define ELAPSED_MS                               32
#define SCREEN_WIDTH                             512
#define SECOND                                   (FPS * ELAPSED_MS)
#define MINUTE                                   (SECOND * 60)
#define HOUR                                     (MINUTE * 60)

#define CTR_FRAMES_PER_SECOND                    FPS_DOUBLE(30) // CTR-NX: 60 con CTR_60FPS
#define CTR_SECONDS_TO_FRAMES(sec)               ((s32)((sec) * CTR_FRAMES_PER_SECOND))

#define SECONDS(x)                               ((s32)(((f32)(x)) * SECOND))
#define MINUTES(x)                               ((s32)(((f32)(x)) * MINUTE))
#define HOURS(x)                                 ((s32)(((f32)(x)) * HOUR))

#define nullptr                                  ((void *)0)

#define internal                                 static
#define local_persist                            static
#define global_variable                          static

#define len(arr)                                 (sizeof(arr) / sizeof(arr[0]))
#define OFFSETOF(TYPE, ELEMENT)                  ((u32)offsetof(TYPE, ELEMENT))
#define CTR_OFFSET_OF_ARRAY(TYPE, MEMBER, INDEX) (offsetof(TYPE, MEMBER) + (u32)(INDEX) * sizeof(((TYPE *)0)->MEMBER[0]))
#define CTR_OFFSET_OF_2D_ARRAY(TYPE, MEMBER, ROW, COLUMN) \
	(offsetof(TYPE, MEMBER) + (u32)(ROW) * sizeof(((TYPE *)0)->MEMBER[0]) + (u32)(COLUMN) * sizeof(((TYPE *)0)->MEMBER[0][0]))

static inline u16 CTR_ReadU16LE(const void *src)
{
#ifdef CTR_NATIVE
	const u8 *bytes = (const u8 *)src;

	return (u16)((u16)bytes[0] | ((u16)bytes[1] << 8));
#else
	return *(const CtrPackedU16 *)src;
#endif
}

static inline s16 CTR_ReadS16LE(const void *src)
{
#ifdef CTR_NATIVE
	return (s16)CTR_ReadU16LE(src);
#else
	return *(const CtrPackedS16 *)src;
#endif
}

static inline u32 CTR_ReadU32LE(const void *src)
{
#ifdef CTR_NATIVE
	const u8 *bytes = (const u8 *)src;

	return (u32)bytes[0] | ((u32)bytes[1] << 8) | ((u32)bytes[2] << 16) | ((u32)bytes[3] << 24);
#else
	return *(const CtrPackedU32 *)src;
#endif
}

static inline u32 CTR_ReadU32AlignedLE(const void *src)
{
#ifdef CTR_NATIVE
	return CTR_ReadU32LE(src);
#else
	return *(const u32 *)src;
#endif
}

static inline u16 CTR_ReadU16AlignedLE(const void *src)
{
#ifdef CTR_NATIVE
	return CTR_ReadU16LE(src);
#else
	return *(const u16 *)src;
#endif
}

static inline void CTR_WriteU16LE(void *dst, u16 value)
{
	u8 *bytes = (u8 *)dst;

	bytes[0] = (u8)value;
	bytes[1] = (u8)(value >> 8);
}

static inline void CTR_WriteU32LE(void *dst, u32 value)
{
	u8 *bytes = (u8 *)dst;

	bytes[0] = (u8)value;
	bytes[1] = (u8)(value >> 8);
	bytes[2] = (u8)(value >> 16);
	bytes[3] = (u8)(value >> 24);
}

static inline void CTR_WriteU32AlignedLE(void *dst, u32 value)
{
#ifdef CTR_NATIVE
	CTR_WriteU32LE(dst, value);
#else
	*(u32 *)dst = value;
#endif
}

// Raw [3] vector array helpers. Arguments must be side-effect-free lvalues.
#define CTR_COPY_VEC3(DST, SRC) \
	do                          \
	{                           \
		(DST)[0] = (SRC)[0];    \
		(DST)[1] = (SRC)[1];    \
		(DST)[2] = (SRC)[2];    \
	} while (0)

#define CTR_SET_VEC3(DST, X, Y, Z) \
	do                             \
	{                              \
		(DST)[0] = (X);            \
		(DST)[1] = (Y);            \
		(DST)[2] = (Z);            \
	} while (0)

// Retail format strings use PsyQ `%ld` for 32-bit values. Keep call sites on
// project-width types while satisfying host printf varargs for the literal.
#define CTR_PRINTF_PSX_LONG(value) ((long)(s32)(value))

#define RGBtoBGR(color)            ((color & 0xFF0000) >> 16) | (color & 0xFF00) | ((color & 0xFF) << 16)

#define GetRed(color)              (color & 0xFF)

#define GetGreen(color)            (color & 0xFF00) >> 8

#define GetBlue(color)             (color & 0xFF0000) >> 16

#define aspectratioupsample(int)   (int   *7) / 4

#define aspectratiodownsample(int) (int * 4) / 7

#endif
