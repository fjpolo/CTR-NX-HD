#pragma once
// CTR-NX: reparto de hilos por núcleo (Horizon no reparte solo: cada hilo se fija a su núcleo).
//   núcleo 0: CtrGame (el juego: lógica, GTE, lista de dibujo y órdenes deko3d; la GPU trabaja en paralelo)
//   núcleo 1: NxAudio (mezcla SPU + XA de ctr-native, remuestreo y salida audout)
//   núcleo 2: NxIo (lectura anticipada del disco), NxWatch (vigilante) y NxLog (runtime.log)
#ifdef __cplusplus
extern "C" {
#endif

void nxThreadPinSelf(const char *name); // fija el hilo actual según la tabla de nx_threads.cpp
void nxThreadsLog(void);                // "[nx:cpu]" con el % de un núcleo de cada hilo fijado
unsigned nxThreadHandle(const char *name); // Handle de un hilo fijado por nombre (INVALID_HANDLE si no)

#ifdef __cplusplus
}
#endif
