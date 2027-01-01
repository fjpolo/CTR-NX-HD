#pragma once
// CTR-NX: menú del port (− y + a la vez), como el de REO-NX/TMB-NX: Dear ImGui dibujado con deko3d encima de la
// imagen presentada. Mientras está abierto el juego queda en pausa (el hilo del juego espera en el bucle del menú
// de NativeRenderer_SwapWindow), el sonido se calla y el juego no ve el mando. Ajustes en sdmc:/switch/ctr-nx/ajustes.ini.
#include <deko3d.h>

#ifdef __cplusplus
extern "C" {
#endif

struct NxSettings
{
	int scale;        // resolución interna x1..x4 (se aplica al reiniciar: los objetivos se crean al arrancar)
	int screenFilter; // 1: suave (bilineal al llevar la imagen a la pantalla), 0: nítido
	int texFilter;    // 1: texturas suavizadas (bilineal), 0: como la PS1
	int aspect;       // 0: 4:3 original, 1: 16:9 estirada
	int showFps;      // contador de FPS en la esquina
	int volume;       // 0..100
	int checkUpdates; // 1: buscar una versión nueva del port al arrancar (nx_update)
	int fpsTarget;    // 60 o 30 imágenes por segundo (la lógica del juego va siempre a 60: con 30 se presenta 1 de cada 2)
	int dither;       // 1: tramado PS1 4x4, 0: desactivado (degradados limpios de 24 bits)
	int modern3d;     // 1: motor 3D moderno (Z-buffer, iluminación 3D, 16:9 real), 0: PS1 clásico
};

struct NxSettings *nxSettings(void);
void nxSettingsLoad(void); // valores de env.txt y, encima, los de ajustes.ini
int nxSettingsActiveScale(void);

// Una vez por imagen del juego (hilo del juego): lee el mando del jugador 1 y abre el menú con − y +.
// presented: 0 si esa imagen no se presentó (modo 30 FPS), para el contador.
void nxMenuFrame(int presented);

// Pantalla de inicio (antes del juego): logotipo del port, búsqueda de actualizaciones y JUGAR.
// Begin la activa (y lanza la búsqueda); Poll se llama una vez por vuelta (lee el mando) y devuelve 1 mientras siga.
int nxStartScreenBegin(void); // 0 si no hay pantalla de inicio (CTR_NX_START=0)
int nxStartScreenPoll(void);
int nxMenuIsOpen(void);
// Una vez por vuelta del bucle de pausa: lee el mando y mueve el menú. Devuelve 1 si cambió algún ajuste.
int nxMenuPoll(void);
// Dibuja el menú (o el contador de FPS) sobre target; nada si no hay nada que dibujar.
void nxMenuRecord(DkDevice device, DkQueue queue, DkCmdBuf cmd, const DkImageView *target, int width, int height, unsigned slot);

// Para la capa SDL (nx_sdl.cpp)
int nxMenuBlocksPad(void);       // el juego ve el mando en reposo (menú abierto o botones aún pulsados al cerrar)
int nxMenuQuitRequested(void);   // "Salir del juego"
int nxMenuAudioPaused(void);
int nxMenuVolume(void);          // 0..100

#ifdef __cplusplus
}
#endif
