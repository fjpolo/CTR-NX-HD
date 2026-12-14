#pragma once
// CTR-NX online: lo que ve el código del juego (game/230/MM_Online.c, unidad main.c) del cliente de salas
// (nx_online.cpp). Solo C: las cabeceras del juego no conviven con las de C++/libnx.

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	NXON_UNCONFIGURED = 0, // sin url/key
	NXON_IDLE = 1,         // fuera de sala
	NXON_BUSY = 2,         // esperando una respuesta que mete en una sala
	NXON_INROOM = 3,
};

enum
{
	NXON_MAX_PLAYERS = 8,
	NXON_MAX_ROOMS = 40,
	NXON_NUM_TRACKS = 18,     // índices de mm_arcadeTracks
	NXON_NUM_CHARACTERS = 15, // Crash .. Fake Crash
};

struct NxOnPlayer
{
	int slot;
	char name[20];
	int character;
	int ready, host, you;
};

struct NxOnRoom
{
	char id[40];
	char code[8];
	char name[24];
	char hostName[20];
	int quick, locked;
	int track, laps, maxPlayers, count;
	char state[12]; // lobby, starting, racing
	float startIn;  // segundos para la salida (-1: no)
};

struct NxOnView
{
	int phase;
	int demo;
	int connecting; // primera llamada en curso
	int online;     // la última llamada llegó al servidor
	struct NxOnRoom room;
	struct NxOnPlayer players[NXON_MAX_PLAYERS];
	int numPlayers;
	int youIndex;
	struct NxOnRoom rooms[NXON_MAX_ROOMS];
	int numRooms;
	int roomsLoaded;
	unsigned roomsSerial;
	unsigned roomSerial;
	char error[48]; // auth, room_full, bad_password, offline...
	unsigned errorSerial;
	char leftReason[24];
};

void nxOnline_Begin(int demo); // al entrar en ONLINE (lanza el hilo de red la primera vez); demo: sin red, salas de mentira
void nxOnline_End(void);   // al salir: deja la sala y para el sondeo
void nxOnline_View(struct NxOnView *out);
int nxOnline_English(void);
const char *nxOnline_Name(void);
void nxOnline_SetName(const char *name);
void nxOnline_Refresh(void);
void nxOnline_Quick(void);
void nxOnline_Create(const char *name, const char *password, int track, int laps, int maxPlayers);
void nxOnline_Join(const char *roomId, const char *password);
void nxOnline_SetPlayer(int character, int ready);
void nxOnline_Host(int track, int laps, int maxPlayers);
void nxOnline_Start(void);
void nxOnline_Cancel(void);
void nxOnline_Leave(void);

#ifdef __cplusplus
}
#endif
