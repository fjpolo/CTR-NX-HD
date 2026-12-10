#ifndef CTR_PTR32_H
#define CTR_PTR32_H

// CTR-NX: punteros de 32 bits para plataformas de 64 bits (Switch AArch64, x86_64).
//
// Las estructuras con disposicion del PS1 (datos del disco parcheados por LOAD_RunPtrMap, asserts de
// sizeof/offsetof) declaran sus campos puntero con CTR_P32(T *). En las compilaciones de 32 bits es un
// puntero normal. Con CTR_NATIVE_LP64 (el juego se compila como C++) es Ptr32<T *>: 4 bytes con
// (direccion - base). La base esta justo por debajo de la imagen del ejecutable, asi que todo lo que se
// guarde en un Ptr32 tiene que vivir en la imagen (.data/.bss, arena MEMPACK estatica, pilas estaticas).
//
// Valores especiales (como en el PS1, el juego guarda centinelas en punteros):
//   - [0, CTR_P32_RAW_LOW)            se guardan tal cual (NULL = 0, etiquetas pequenas)
//   - [CTR_P32_RAW_HIGH, 0xffffffff]  extension de signo (-1, -2...)

#include <ctr_types.h>

#if defined(CTR_NATIVE_LP64)

#if !defined(__cplusplus)
#error "CTR_NATIVE_LP64 compila el juego como C++ (ver docs/PLAN.md de CTR-NX)"
#endif

#include <stdint.h>
#include <stddef.h>
#include <type_traits>

#define CTR_P32_RAW_LOW  0x00100000u
#define CTR_P32_RAW_HIGH 0xfff00000u

#if defined(__SWITCH__)
// Switch: la base sale de la dirección de carga del NRO (_start, primera instrucción de la imagen, desplazamiento 0)
// alineada a 1 MiB menos 1 MiB. Es una cuenta en línea, sin llamada, y vale ya en la inicialización estática (crt0
// aplica las reubicaciones antes de los constructores).
// OJO: NO usar __start__: en el switch.ld de devkitPro es un símbolo ABSOLUTO (vale 0 y no se reubica), así que la
// base salía 0xfff00000... y en la consola, con el NRO cargado arriba, todo Ptr32 caía fuera de la ventana y el
// programa abortaba antes de main (pantalla negra sin runtime.log). En Ryujinx funcionaba por cargar en 0x8000000.
extern "C" char _start[];
static inline uintptr_t CtrPtr32_Base(void)
{
	return (((uintptr_t)_start) & ~(uintptr_t)0xFFFFF) - (uintptr_t)0x100000;
}
#else
extern "C" uintptr_t CtrPtr32_Base(void);
#endif
extern "C" void CtrPtr32_OutOfWindow(uintptr_t address, const char *what) __attribute__((noreturn));

static inline u32 CtrPtr32_Encode(const void *pointer)
{
	uintptr_t address = (uintptr_t)pointer;
	if (address < CTR_P32_RAW_LOW)
	{
		return (u32)address;
	}
	if (address >= (uintptr_t)(intptr_t)(s32)CTR_P32_RAW_HIGH)
	{
		return (u32)address;
	}
	uintptr_t offset = address - CtrPtr32_Base();
	if (__builtin_expect(offset < CTR_P32_RAW_LOW || offset >= CTR_P32_RAW_HIGH, 0))
	{
		CtrPtr32_OutOfWindow(address, "encode");
	}
	return (u32)offset;
}

static inline void *CtrPtr32_Decode(u32 value)
{
	if (value < CTR_P32_RAW_LOW)
	{
		return (void *)(uintptr_t)value;
	}
	if (value >= CTR_P32_RAW_HIGH)
	{
		return (void *)(intptr_t)(s32)value;
	}
	return (void *)(CtrPtr32_Base() + value);
}

extern "C++"
{
	template <typename P> struct Ptr32;

	template <typename T> struct Ptr32<T *>
	{
		u32 raw;

		Ptr32() = default;
#if defined(CTR_PTR32_PROBE_VARARGS)
		// Solo para el sondeo tools/probe-varargs.sh: con una copia no trivial, g++ rechaza pasar un Ptr32 por '...'.
		Ptr32(const Ptr32 &o) : raw(o.raw) {}
#else
		Ptr32(const Ptr32 &) = default;
#endif
		Ptr32 &operator=(const Ptr32 &) = default;

		// constexpr: un NULL en un inicializador estatico queda como constante (sin inicializacion dinamica).
		constexpr Ptr32(T *pointer)
		    : raw(__builtin_is_constant_evaluated() && pointer == nullptr ? 0u : CtrPtr32_Encode((const void *)pointer))
		{
		}

		// C deja asignar cualquier puntero a cualquier campo puntero: se mantiene.
		template <typename U>
		constexpr Ptr32(U *pointer)
		    : raw(__builtin_is_constant_evaluated() && pointer == nullptr ? 0u : CtrPtr32_Encode((const void *)pointer))
		{
		}
		template <typename U> Ptr32(const Ptr32<U *> &other) : raw(other.raw) {}

		T *get() const { return (T *)CtrPtr32_Decode(raw); }
		operator T *() const { return get(); }
		template <typename U> explicit operator U *() const { return (U *)CtrPtr32_Decode(raw); }

		T *operator->() const { return get(); }

		Ptr32 &operator+=(ptrdiff_t n)
		{
			*this = get() + n;
			return *this;
		}
		Ptr32 &operator-=(ptrdiff_t n)
		{
			*this = get() - n;
			return *this;
		}
		Ptr32 &operator++()
		{
			*this = get() + 1;
			return *this;
		}
		Ptr32 &operator--()
		{
			*this = get() - 1;
			return *this;
		}
		T *operator++(int)
		{
			T *old = get();
			*this = old + 1;
			return old;
		}
		T *operator--(int)
		{
			T *old = get();
			*this = old - 1;
			return old;
		}
	};
}

// CTR_U32_TO_PTR acepta un entero (direccion codificada de 32 bits) o, por comodidad, un puntero
// (entonces no hace nada): asi un cast (T *)x del codigo original sirve para los dos casos.
extern "C++"
{
	template <typename V> static inline void *CtrPtr32_DecodeAny(V value)
	{
		static_assert(std::is_integral<V>::value || std::is_enum<V>::value, "CTR_U32_TO_PTR: tipo no soportado");
		return CtrPtr32_Decode((u32)value);
	}
	template <typename T> static inline void *CtrPtr32_DecodeAny(T *pointer) { return (void *)pointer; }
	template <typename T> static inline void *CtrPtr32_DecodeAny(const Ptr32<T *> &pointer) { return (void *)pointer.get(); }
}

// Puntero de 32 bits en una estructura con disposicion del PS1.
#define CTR_P32(...)                        Ptr32<__VA_ARGS__>
// Puntero a funcion de 32 bits: CTR_P32_FN(void, funcThTick, struct Thread *)
#define CTR_P32_FN(ret, name, ...)          Ptr32<ret (*)(__VA_ARGS__)> name
// Valor de 32 bits que el PS1 guardaba como direccion (para enteros que llevan punteros).
#define CTR_PTR_TO_U32(pointer)             CtrPtr32_Encode((const void *)(pointer))
#define CTR_U32_TO_PTR(type, value)         ((type)CtrPtr32_DecodeAny((value)))
// Direccion REAL del host (para aritmetica con size_t/uintptr_t), nunca el valor codificado.
#define CTR_PTR_TO_HOST(pointer)            ((uintptr_t)(const void *)(pointer))

#else

#define CTR_P32(...)               __VA_ARGS__
#define CTR_P32_FN(ret, name, ...) ret (*name)(__VA_ARGS__)
#define CTR_PTR_TO_U32(pointer)     ((u32)(pointer))
#define CTR_U32_TO_PTR(type, value) ((type)(value))
#define CTR_PTR_TO_HOST(pointer)    ((uintptr_t)(const void *)(pointer))

#endif

#endif
