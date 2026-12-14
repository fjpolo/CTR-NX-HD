#pragma once
// CTR-NX online: salas entre consolas Switch con Supabase (work/online/supabase/schema.sql).
//
// Un hilo de red (núcleo 2, prioridad baja) llama por HTTPS a las funciones ctr_* del proyecto de Supabase (PostgREST,
// /rest/v1/rpc/...) con libcurl, reutilizando la conexión. La interfaz (game/230/MM_Online.c, hilo del juego) solo pide
// órdenes y lee una copia del estado: nunca espera a la red.
//
// Configuración (sdmc:/switch/ctr-nx/online.ini, la crea la consola la primera vez):
//   url=https://<proyecto>.supabase.co     key=<clave pública anon / publishable>
//   id=<uuid> secret=<hex>   (identidad del jugador, generada al azar)   nombre=<apodo>
// Si url o key no están, se usan los de la compilación (CTR_NX_SUPABASE_URL / CTR_NX_SUPABASE_KEY).

#ifdef __cplusplus
extern "C" {
#endif

// Sockets y curl compartidos con el actualizador (cuenta de referencias).
int nxNetAcquire(void); // 1 si hay sockets y curl
void nxNetRelease(void);

// Las pantallas online son del juego (game/230/MM_Online.c) y hablan con este cliente por nx_online_game.h.

#ifdef __cplusplus
}

namespace nxo
{

constexpr int kMaxPlayers = 8;
constexpr int kMaxRooms = 40;
constexpr int kNumTracks = 18;
constexpr int kNumCharacters = 15;

enum class Phase
{
	Unconfigured, // sin url/key
	Idle,         // fuera de sala
	Busy,         // esperando una respuesta que cambia de pantalla (partida rápida, crear, entrar)
	InRoom,
};

struct Player
{
	int slot;
	char name[20];
	int character;
	bool ready, host, you;
};

struct Room
{
	char id[40];
	char code[8];
	char name[24];
	char hostName[20];
	bool quick, locked;
	int track, laps, maxPlayers, count;
	char state[12]; // lobby, starting, racing
	float startIn;  // segundos para la salida (-1: no)
};

struct Snapshot
{
	Phase phase;
	bool demo;
	bool connecting;   // primera llamada (ctr_hello) en curso
	bool online;       // la última llamada llegó al servidor
	Room room;         // si phase == InRoom
	Player players[kMaxPlayers];
	int numPlayers;
	int youIndex;      // índice en players (-1)
	Room rooms[kMaxRooms];
	int numRooms;
	bool roomsLoaded;
	unsigned roomsSerial; // cambia con cada lista nueva
	unsigned roomSerial;  // cambia con cada estado de sala nuevo
	char error[48];       // código del último error ('' si no hay): auth, room_full, bad_password, offline...
	unsigned errorSerial; // cambia con cada error nuevo
	char leftReason[24];  // por qué se salió de la sala sin pedirlo (not_in_room, room_gone)
};

void init();       // lee online.ini (crea la identidad la primera vez); no toca la red
void begin(bool demo); // abre la sesión: lanza el hilo (o el modo de demostración sin red)
void end();        // al cerrar las pantallas online: sale de la sala y para el sondeo (el hilo sigue para la próxima vez)
void shutdown();   // al salir del juego

void snapshot(Snapshot *out);
const char *playerName();
void setPlayerName(const char *name);
bool configured();

void refreshRooms();
void quickMatch();
void createRoom(const char *name, const char *password, int track, int laps, int maxPlayers);
void joinRoom(const char *roomId, const char *password);
void setPlayer(int character, bool ready);
void hostSettings(int track, int laps, int maxPlayers);
void startRace();
void cancelStart();
void leaveRoom();

} // namespace nxo
#endif
