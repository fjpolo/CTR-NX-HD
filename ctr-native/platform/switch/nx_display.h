#pragma once
// CTR-NX: lo que la unidad del juego (main.c, C++ sin <switch.h>: sus tipos u64/s64 chocan con los de libnx) necesita
// del sistema. Implementado en nx_display.cpp, nx_main.cpp y nx_disc.cpp.
#ifdef __cplusplus
extern "C" {
#endif

void *nxDisplayWindow(void);                  // NWindow* por defecto (para el swapchain de deko3d)
int nxEnvInt(const char *name, int fallback); // variable de env.txt como entero
void nxLogFlush(void);                         // vuelca el registro en memoria a runtime.log y lo confirma en la SD
void nxPerfFrame(void);                        // una vez por imagen presentada (contadores, [nx:cpu])

// Diagnóstico (nx_main.cpp). nxPhase escribe "[nx:fase] nombre" y lo confirma en la SD al momento: si la consola se
// cuelga, runtime.log dice hasta dónde llegó. nxHeartbeat lo llama el juego en cada VBlank; si deja de llegar, el
// vigilante (núcleo 2) pausa el hilo del juego un instante y anota su PC y su pila de llamadas.
void nxPhase(const char *name);
void nxHeartbeat(void);
void nxFatal(const char *what); // registra, confirma el log y cierra el programa con error (sin fatal del sistema)

// Disco (nx_disc.cpp): lectura nativa del BIN con FsFile y lectura anticipada en el hilo NxIo (núcleo 2).
int nxDiscOpen(const char *path);                  // 1 si se abrió
int nxDiscReady(void);                             // 1 si hay disco abierto
int nxDiscReadRaw(unsigned lba, void *sector2352); // un sector crudo de 2352 bytes; 1 si se leyó entero
void nxDiscClose(void);

// Modo de prueba (nx_autotest.cpp), solo con CTR_NX_AUTOKEYS / CTR_NX_AUTOREPEAT / CTR_NX_DUMP en env.txt.
unsigned long long nxAutoButtons(void);
int nxAutoActive(void);
int nxDumpEnabled(void);
int nxDumpDue(void);
void nxDumpWrite(const unsigned char *rgba, int w, int h, const unsigned char *vram);

#ifdef __cplusplus
}
#endif
