#pragma once
// CTR-NX: actualizador automático (como el de REO-NX). Al arrancar busca en segundo plano (núcleo 2, prioridad baja) una
// versión más nueva del port en su proyecto de GitLab; si la hay, avisa en pantalla y el menú del port (− y +) la ofrece.
// Al aceptar la descarga, la verifica (tamaño, SHA-256, la marca del actualizador y la versión del propio NRO) y la
// instala en lugar de este NRO; al salir del juego se abre la nueva. Solo se actualiza el NRO: el disco del jugador, sus
// partidas y ajustes nunca vienen de la red.
//
// Nada se publica desde este código. Una versión para él es: una release de GitLab con etiqueta "<mayor>.<menor>[.<parche>]"
// en kUpdateProject y, en su paquete genérico "ctr-nx/<etiqueta>/", los archivos update-info.txt
// ("CTRNXUP1 <etiqueta> <tamaño> <sha256>") y ctr-nx.nro (work/tools/package_update.py los prepara en local).

#ifdef __cplusplus
extern "C" {
#endif

void nxUpdateSetNroPath(const char *path); // argv[0] de hbloader (sdmc:/switch/ctr-nx/ctr-nx.nro)
void nxUpdateStart(void);                  // lanza la búsqueda (una vez); nada si no se puede reemplazar el NRO
void nxUpdateStop(void);                   // al salir: cancela y espera al hilo

enum NxUpdateUi
{
	NX_UPDATE_NONE = 0,     // nada que hacer con A
	NX_UPDATE_DOWNLOAD = 1, // A: descargar la versión nueva
	NX_UPDATE_CANCEL = 2,   // A: cancelar la descarga
	NX_UPDATE_RESTART = 3,  // A: salir para abrir la versión instalada
	NX_UPDATE_RETRY = 4,    // A: buscar otra vez
};
enum NxUpdatePhase
{
	NX_UPDATE_PHASE_UNAVAILABLE = 0, // el NRO no está en sdmc:/switch/ (no se puede reemplazar)
	NX_UPDATE_PHASE_IDLE,            // búsqueda desactivada o sin empezar
	NX_UPDATE_PHASE_CHECKING,
	NX_UPDATE_PHASE_TIMEOUT,         // buscando hace más de 15 s
	NX_UPDATE_PHASE_CURRENT,
	NX_UPDATE_PHASE_UNPUBLISHED,
	NX_UPDATE_PHASE_OFFLINE,
	NX_UPDATE_PHASE_AVAILABLE,
	NX_UPDATE_PHASE_DOWNLOADING,
	NX_UPDATE_PHASE_VERIFYING,
	NX_UPDATE_PHASE_INSTALLED,
	NX_UPDATE_PHASE_FAILED,
};
// Para la pantalla de inicio.
int nxUpdatePhase(void);
void nxUpdateLatest(char *text, unsigned size);              // la versión publicada ("" si no se sabe)
void nxUpdateDetail(int english, char *text, unsigned size); // por qué falló
float nxUpdateProgress(void);                                // 0..1 durante la descarga
void nxUpdateDownload(void);
void nxUpdateCancel(void);
void nxUpdateRetry(void);

// Estado para el menú: texto corto (en el idioma pedido) y lo que haría A.
int nxUpdateStatus(int english, char *text, unsigned size);
// A en la fila del menú. Devuelve 1 si hay que salir del juego (reiniciar en la versión nueva).
int nxUpdateAction(int english);
// Aviso breve en pantalla: 1 y el texto mientras dure (unos segundos tras encontrar una versión nueva o instalarla).
int nxUpdateToast(int english, char *text, unsigned size);

#ifdef __cplusplus
}
#endif
