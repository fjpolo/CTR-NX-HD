// CTR-NX online: cliente de salas sobre Supabase (ver nx_online.h y work/online/supabase/schema.sql).
#include "nx_online.h"
#include "nx_online_game.h"
#include "nx_display.h"

#include <curl/curl.h>
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef CTR_NX_SUPABASE_URL
#define CTR_NX_SUPABASE_URL ""
#endif
#ifndef CTR_NX_SUPABASE_KEY
#define CTR_NX_SUPABASE_KEY ""
#endif

// ================================================================================================ sockets y curl
namespace
{
std::mutex g_netMutex;
int g_netRefs = 0;
bool g_netSockets = false, g_netCurl = false;
} // namespace

extern "C" int nxNetAcquire(void)
{
	std::lock_guard<std::mutex> lock(g_netMutex);
	if (g_netRefs == 0)
	{
		const Result rc = socketInitializeDefault();
		g_netSockets = R_SUCCEEDED(rc);
		g_netCurl = g_netSockets && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
		std::fprintf(stderr, "[nx:red] sockets rc 0x%x, curl %d\n", (unsigned)rc, g_netCurl ? 1 : 0);
	}
	++g_netRefs;
	return g_netCurl ? 1 : 0;
}

extern "C" void nxNetRelease(void)
{
	std::lock_guard<std::mutex> lock(g_netMutex);
	if (g_netRefs <= 0 || --g_netRefs > 0)
		return;
	if (g_netCurl)
		curl_global_cleanup();
	if (g_netSockets)
		socketExit();
	g_netCurl = g_netSockets = false;
	std::fprintf(stderr, "[nx:red] sockets cerrados\n");
}

namespace
{
using nxo::Phase;

// ================================================================================================ JSON mínimo
struct J
{
	enum Type
	{
		Null,
		Bool,
		Num,
		Str,
		Arr,
		Obj
	} type = Null;
	bool b = false;
	double n = 0;
	std::string s;
	std::vector<J> a;
	std::vector<std::pair<std::string, J>> o;

	const J *get(const char *k) const
	{
		for (const auto &p : o)
			if (p.first == k)
				return &p.second;
		return nullptr;
	}
	int i(const char *k, int def = 0) const
	{
		const J *v = get(k);
		return v && v->type == Num ? int(v->n) : v && v->type == Bool ? int(v->b) : def;
	}
	double d(const char *k, double def = 0) const
	{
		const J *v = get(k);
		return v && v->type == Num ? v->n : def;
	}
	bool t(const char *k) const
	{
		const J *v = get(k);
		return v && ((v->type == Bool && v->b) || (v->type == Num && v->n != 0));
	}
	std::string str(const char *k) const
	{
		const J *v = get(k);
		return v && v->type == Str ? v->s : std::string();
	}
};

struct JParser
{
	const char *p, *e;
	void ws()
	{
		while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
			++p;
	}
	bool lit(const char *w)
	{
		const size_t n = std::strlen(w);
		if (size_t(e - p) >= n && !std::memcmp(p, w, n))
		{
			p += n;
			return true;
		}
		return false;
	}
	static void utf8(std::string &out, unsigned c)
	{
		if (c < 0x80)
			out += char(c);
		else if (c < 0x800)
		{
			out += char(0xC0 | (c >> 6));
			out += char(0x80 | (c & 0x3F));
		}
		else
		{
			out += char(0xE0 | (c >> 12));
			out += char(0x80 | ((c >> 6) & 0x3F));
			out += char(0x80 | (c & 0x3F));
		}
	}
	bool string(std::string &out)
	{
		if (p >= e || *p != '"')
			return false;
		++p;
		while (p < e && *p != '"')
		{
			if (*p == '\\' && p + 1 < e)
			{
				++p;
				switch (*p)
				{
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'u':
					if (e - p >= 5)
					{
						char hex[5] = {p[1], p[2], p[3], p[4], 0};
						utf8(out, unsigned(std::strtoul(hex, nullptr, 16)));
						p += 4;
					}
					break;
				default: out += *p; break;
				}
				++p;
			}
			else
				out += *p++;
		}
		if (p >= e)
			return false;
		++p;
		return true;
	}
	bool value(J &v, int depth = 0)
	{
		if (depth > 32)
			return false;
		ws();
		if (p >= e)
			return false;
		if (*p == '{')
		{
			v.type = J::Obj;
			++p;
			ws();
			if (p < e && *p == '}')
			{
				++p;
				return true;
			}
			for (;;)
			{
				ws();
				std::pair<std::string, J> kv;
				if (!string(kv.first))
					return false;
				ws();
				if (p >= e || *p++ != ':')
					return false;
				if (!value(kv.second, depth + 1))
					return false;
				v.o.push_back(std::move(kv));
				ws();
				if (p < e && *p == ',')
				{
					++p;
					continue;
				}
				if (p < e && *p == '}')
				{
					++p;
					return true;
				}
				return false;
			}
		}
		if (*p == '[')
		{
			v.type = J::Arr;
			++p;
			ws();
			if (p < e && *p == ']')
			{
				++p;
				return true;
			}
			for (;;)
			{
				J item;
				if (!value(item, depth + 1))
					return false;
				v.a.push_back(std::move(item));
				ws();
				if (p < e && *p == ',')
				{
					++p;
					continue;
				}
				if (p < e && *p == ']')
				{
					++p;
					return true;
				}
				return false;
			}
		}
		if (*p == '"')
		{
			v.type = J::Str;
			return string(v.s);
		}
		if (lit("true"))
		{
			v.type = J::Bool;
			v.b = true;
			return true;
		}
		if (lit("false"))
		{
			v.type = J::Bool;
			return true;
		}
		if (lit("null"))
			return true;
		char *end = nullptr;
		v.n = std::strtod(p, &end);
		if (end == p)
			return false;
		v.type = J::Num;
		p = end;
		return true;
	}
};

bool parseJson(const std::string &text, J &out)
{
	JParser jp{text.data(), text.data() + text.size()};
	return jp.value(out);
}

std::string jsonEscape(const std::string &s)
{
	std::string out = "\"";
	for (unsigned char c : s)
	{
		if (c == '"' || c == '\\')
		{
			out += '\\';
			out += char(c);
		}
		else if (c < 0x20)
		{
			char buf[8];
			std::snprintf(buf, sizeof buf, "\\u%04x", c);
			out += buf;
		}
		else
			out += char(c);
	}
	return out + "\"";
}

// Copia UTF-8 sin cortar un carácter por la mitad.
void copyUtf8(char *dst, size_t size, const std::string &src)
{
	size_t n = std::min(src.size(), size - 1);
	while (n > 0 && n < src.size() && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80)
		--n;
	std::memcpy(dst, src.data(), n);
	dst[n] = 0;
}

// ================================================================================================ configuración
const char *kIni = CTR_NX_ROOT "/online.ini";
std::string g_url = CTR_NX_SUPABASE_URL, g_key = CTR_NX_SUPABASE_KEY;
std::string g_id, g_secret, g_name;
bool g_inited = false;

std::string hex(const u8 *b, size_t n)
{
	static const char *d = "0123456789abcdef";
	std::string s;
	for (size_t i = 0; i < n; ++i)
	{
		s += d[b[i] >> 4];
		s += d[b[i] & 15];
	}
	return s;
}

std::string newUuid()
{
	u8 b[16];
	randomGet(b, sizeof b);
	b[6] = (b[6] & 0x0F) | 0x40;
	b[8] = (b[8] & 0x3F) | 0x80;
	const std::string h = hex(b, 16);
	return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
}

std::string upperAscii(std::string s)
{
	for (char &c : s)
		if (c >= 'a' && c <= 'z')
			c = char(c - 'a' + 'A');
	return s;
}

// Apodo de la cuenta de la consola (si el sistema lo da); si no, JUGADOR y tres cifras.
std::string consoleNickname()
{
	std::string name;
	if (R_SUCCEEDED(accountInitialize(AccountServiceType_Application)))
	{
		AccountUid uid{};
		if (R_SUCCEEDED(accountGetPreselectedUser(&uid)) || R_SUCCEEDED(accountGetLastOpenedUser(&uid)))
		{
			AccountProfile prof;
			if (accountUidIsValid(&uid) && R_SUCCEEDED(accountGetProfile(&prof, uid)))
			{
				AccountUserData ud;
				AccountProfileBase base;
				if (R_SUCCEEDED(accountProfileGet(&prof, &ud, &base)))
					name.assign(base.nickname, strnlen(base.nickname, sizeof base.nickname));
				accountProfileClose(&prof);
			}
		}
		accountExit();
	}
	if (name.empty())
	{
		u8 r[2];
		randomGet(r, 2);
		char buf[24];
		std::snprintf(buf, sizeof buf, "JUGADOR%03u", unsigned((r[0] | (r[1] << 8)) % 1000));
		name = buf;
	}
	char clipped[17];
	copyUtf8(clipped, sizeof clipped, upperAscii(name));
	return clipped;
}

void saveIni()
{
	if (FILE *f = std::fopen(kIni, "w"))
	{
		std::fprintf(f, "# CTR-NX online (Supabase). url y key: los del proyecto; id y secret: tu identidad (no la compartas).\n");
		std::fprintf(f, "url=%s\nkey=%s\nid=%s\nsecret=%s\nnombre=%s\n", g_url.c_str(), g_key.c_str(), g_id.c_str(), g_secret.c_str(),
		             g_name.c_str());
		std::fclose(f);
	}
}

std::string trimmed(const char *s)
{
	std::string v(s);
	while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ' || v.back() == '\t'))
		v.pop_back();
	size_t a = 0;
	while (a < v.size() && (v[a] == ' ' || v[a] == '\t'))
		++a;
	return v.substr(a);
}

// ================================================================================================ estado compartido
std::mutex g_mx;
std::condition_variable g_cv;
nxo::Snapshot g_snap{};
u64 g_startTick = 0; // momento en que llegó start_in
bool g_demo = false;
std::atomic<bool> g_active{false}, g_browsing{false}, g_quit{false};
std::atomic<unsigned> g_epoch{0}; // cambia al salir o cancelar: las respuestas viejas que meten en una sala se deshacen

enum class Op
{
	Hello,
	Rooms,
	Quick,
	Create,
	Join,
	SetPlayer,
	Host,
	Start,
	Cancel,
	Leave,
};

struct Cmd
{
	Op op;
	unsigned epoch;
	std::string a, b, room; // nombre/contraseña o id de sala
	int i0 = 0, i1 = 0, i2 = 0;
	bool flag = false;
};
std::deque<Cmd> g_queue;

Thread g_thread;
bool g_threadLive = false;

void setError(const char *code)
{
	std::snprintf(g_snap.error, sizeof g_snap.error, "%s", code);
	++g_snap.errorSerial;
	std::fprintf(stderr, "[nx:online] error: %s\n", code);
}

void push(Cmd c)
{
	{
		std::lock_guard<std::mutex> lock(g_mx);
		c.epoch = g_epoch.load();
		g_queue.push_back(std::move(c));
	}
	g_cv.notify_one();
}

// ================================================================================================ HTTP
CURL *g_curl = nullptr;
curl_slist *g_headers = nullptr;

size_t sinkWrite(char *data, size_t size, size_t n, void *user)
{
	std::string *s = static_cast<std::string *>(user);
	if (s->size() > (512u << 10))
		return 0;
	s->append(data, size * n);
	return size * n;
}

// Resultado de una llamada: ok + JSON, o el código de error ('offline', 'server' o el CTR:<código> de la función).
struct Reply
{
	bool ok = false;
	J json;
	std::string error;
};

Reply rpc(const char *fn, const std::string &body)
{
	Reply r;
	if (!g_curl)
	{
		g_curl = curl_easy_init();
		std::string apikey = "apikey: " + g_key;
		g_headers = curl_slist_append(g_headers, apikey.c_str());
		// Las claves anon antiguas son JWT (eyJ...) y van también como Bearer; las nuevas (sb_publishable_) solo en apikey.
		if (g_key.rfind("eyJ", 0) == 0)
			g_headers = curl_slist_append(g_headers, ("Authorization: Bearer " + g_key).c_str());
		g_headers = curl_slist_append(g_headers, "Content-Type: application/json");
		g_headers = curl_slist_append(g_headers, "Accept: application/json");
	}
	if (!g_curl)
	{
		r.error = "offline";
		return r;
	}
	std::string url = g_url;
	while (!url.empty() && url.back() == '/')
		url.pop_back();
	url += "/rest/v1/rpc/";
	url += fn;
	std::string out;
	CURL *c = g_curl;
	curl_easy_setopt(c, CURLOPT_URL, url.c_str());
	curl_easy_setopt(c, CURLOPT_USERAGENT, "CTR-NX-online/1");
	curl_easy_setopt(c, CURLOPT_HTTPHEADER, g_headers);
	curl_easy_setopt(c, CURLOPT_POST, 1L);
	curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
	curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(body.size()));
	curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTPS));
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, 12L);
	curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sinkWrite);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
	const u64 t0 = armGetSystemTick();
	const CURLcode rc = curl_easy_perform(c);
	long http = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
	const unsigned ms = unsigned((armGetSystemTick() - t0) * 1000 / armGetSystemTickFreq());
	if (rc != CURLE_OK)
	{
		std::fprintf(stderr, "[nx:online] %s: %s (%u ms)\n", fn, curl_easy_strerror(rc), ms);
		r.error = "offline";
		return r;
	}
	J j;
	const bool parsed = parseJson(out, j);
	if (http >= 200 && http < 300 && parsed)
	{
		r.ok = true;
		r.json = std::move(j);
		return r;
	}
	const std::string msg = parsed && j.type == J::Obj ? j.str("message") : std::string();
	r.error = msg.rfind("CTR:", 0) == 0 ? msg.substr(4) : http == 404 ? "no_schema" : http == 401 || http == 403 ? "bad_key" : "server";
	std::fprintf(stderr, "[nx:online] %s: HTTP %ld %s (%u ms)\n", fn, http, msg.empty() ? out.substr(0, 120).c_str() : msg.c_str(), ms);
	return r;
}

std::string authBody(bool withName)
{
	std::string b = "{\"p_player\":" + jsonEscape(g_id) + ",\"p_secret\":" + jsonEscape(g_secret);
	if (withName)
	{
		std::lock_guard<std::mutex> lock(g_mx);
		b += ",\"p_name\":" + jsonEscape(g_name);
	}
	return b;
}

void readRoom(const J &r, nxo::Room &out, u64 now)
{
	out = nxo::Room{};
	copyUtf8(out.id, sizeof out.id, r.str("id"));
	copyUtf8(out.code, sizeof out.code, r.str("code"));
	copyUtf8(out.name, sizeof out.name, r.str("name"));
	copyUtf8(out.hostName, sizeof out.hostName, r.str("host"));
	copyUtf8(out.state, sizeof out.state, r.str("state"));
	out.quick = r.str("kind") == "quick";
	out.locked = r.t("locked");
	out.track = std::clamp(r.i("track"), 0, nxo::kNumTracks - 1);
	out.laps = r.i("laps", 3);
	out.maxPlayers = std::clamp(r.i("max", 8), 2, nxo::kMaxPlayers);
	out.count = r.i("count");
	out.startIn = float(r.d("start_in", -1));
	(void)now;
}

// Estado de sala (respuesta de casi todas las funciones) a la copia compartida. Bajo g_mx.
void applyState(const J &j)
{
	const J *room = j.get("room");
	if (!room || room->type != J::Obj)
		return;
	const u64 now = armGetSystemTick();
	readRoom(*room, g_snap.room, now);
	g_startTick = now;
	g_snap.numPlayers = 0;
	g_snap.youIndex = -1;
	if (const J *ps = j.get("players"); ps && ps->type == J::Arr)
		for (const J &p : ps->a)
		{
			if (g_snap.numPlayers >= nxo::kMaxPlayers)
				break;
			nxo::Player &pl = g_snap.players[g_snap.numPlayers];
			pl.slot = std::clamp(p.i("slot"), 0, 7);
			copyUtf8(pl.name, sizeof pl.name, p.str("name"));
			pl.character = std::clamp(p.i("character"), 0, nxo::kNumCharacters - 1);
			pl.ready = p.t("ready");
			pl.host = p.t("host");
			pl.you = p.t("you");
			if (pl.you)
				g_snap.youIndex = g_snap.numPlayers;
			++g_snap.numPlayers;
		}
	g_snap.room.count = g_snap.numPlayers;
	g_snap.phase = Phase::InRoom;
	g_snap.leftReason[0] = 0;
	++g_snap.roomSerial;
}

// ================================================================================================ órdenes
bool g_helloDone = false;

void markOnline(bool on)
{
	std::lock_guard<std::mutex> lock(g_mx);
	g_snap.online = on;
	g_snap.connecting = false;
}

bool hello()
{
	Reply r = rpc("ctr_hello", authBody(true) + "}");
	if (!r.ok)
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_snap.connecting = false;
		g_snap.online = false;
		setError(r.error.c_str());
		return false;
	}
	markOnline(true);
	// Si una sesión anterior se quedó en una sala (cierre brusco), se sale.
	if (const J *room = r.json.get("room"); room && room->type == J::Str)
		rpc("ctr_leave", authBody(false) + "}");
	std::fprintf(stderr, "[nx:online] conectado como %s\n", g_name.c_str());
	return true;
}

void listRooms()
{
	Reply r = rpc("ctr_list_rooms", authBody(false) + "}");
	std::lock_guard<std::mutex> lock(g_mx);
	g_snap.online = r.ok || r.error != "offline";
	if (!r.ok)
	{
		setError(r.error.c_str());
		return;
	}
	g_snap.numRooms = 0;
	if (r.json.type == J::Arr)
		for (const J &x : r.json.a)
			if (g_snap.numRooms < nxo::kMaxRooms)
				readRoom(x, g_snap.rooms[g_snap.numRooms++], 0);
	g_snap.roomsLoaded = true;
	++g_snap.roomsSerial;
}

// Respuesta que mete en una sala (partida rápida, crear, entrar).
void enterReply(const Cmd &c, Reply &r)
{
	if (r.ok && c.epoch != g_epoch.load())
	{
		// Se canceló mientras tanto: fuera.
		rpc("ctr_leave", authBody(false) + "}");
		return;
	}
	std::lock_guard<std::mutex> lock(g_mx);
	g_snap.online = r.ok || r.error != "offline";
	if (r.ok)
	{
		applyState(r.json);
		std::fprintf(stderr, "[nx:online] en la sala %s (%s), %d jugadores\n", g_snap.room.code, g_snap.room.quick ? "rápida" : "privada",
		             g_snap.numPlayers);
	}
	else
	{
		g_snap.phase = Phase::Idle;
		setError(r.error.c_str());
	}
}

// Respuesta dentro de la sala (latido, personaje, ajustes, salida).
void roomReply(const Cmd *c, Reply &r)
{
	std::lock_guard<std::mutex> lock(g_mx);
	if ((c && c->epoch != g_epoch.load()) || g_snap.phase != Phase::InRoom)
		return;
	g_snap.online = r.ok || r.error != "offline";
	if (r.ok)
	{
		applyState(r.json);
		return;
	}
	if (r.error == "not_in_room" || r.error == "room_gone")
	{
		g_snap.phase = Phase::Idle;
		std::snprintf(g_snap.leftReason, sizeof g_snap.leftReason, "%s", r.error.c_str());
		g_epoch.fetch_add(1);
		std::fprintf(stderr, "[nx:online] fuera de la sala: %s\n", r.error.c_str());
		return;
	}
	if (r.error != "offline")
		setError(r.error.c_str());
}

std::string roomArg(const Cmd &c) { return ",\"p_room\":" + jsonEscape(c.room); }

void exec(const Cmd &c)
{
	switch (c.op)
	{
	case Op::Hello: hello(); break;
	case Op::Rooms: listRooms(); break;
	case Op::Quick:
	{
		Reply r = rpc("ctr_quick_match", authBody(true) + "}");
		enterReply(c, r);
		break;
	}
	case Op::Create:
	{
		char nums[96];
		std::snprintf(nums, sizeof nums, ",\"p_track\":%d,\"p_laps\":%d,\"p_max\":%d}", c.i0, c.i1, c.i2);
		Reply r = rpc("ctr_create_room", authBody(true) + ",\"p_room_name\":" + jsonEscape(c.a) + ",\"p_password\":" + jsonEscape(c.b) + nums);
		enterReply(c, r);
		break;
	}
	case Op::Join:
	{
		Reply r = rpc("ctr_join_room", authBody(true) + roomArg(c) + ",\"p_password\":" + jsonEscape(c.b) + "}");
		enterReply(c, r);
		break;
	}
	case Op::SetPlayer:
	{
		char args[64];
		std::snprintf(args, sizeof args, ",\"p_character\":%d,\"p_ready\":%s}", c.i0, c.flag ? "true" : "false");
		Reply r = rpc("ctr_set_player", authBody(false) + roomArg(c) + args);
		roomReply(&c, r);
		break;
	}
	case Op::Host:
	{
		char args[80];
		std::snprintf(args, sizeof args, ",\"p_track\":%d,\"p_laps\":%d,\"p_max\":%d}", c.i0, c.i1, c.i2);
		Reply r = rpc("ctr_host_settings", authBody(false) + roomArg(c) + args);
		roomReply(&c, r);
		break;
	}
	case Op::Start:
	{
		Reply r = rpc("ctr_start", authBody(false) + roomArg(c) + "}");
		roomReply(&c, r);
		break;
	}
	case Op::Cancel:
	{
		Reply r = rpc("ctr_cancel_start", authBody(false) + roomArg(c) + "}");
		roomReply(&c, r);
		break;
	}
	case Op::Leave: rpc("ctr_leave", authBody(false) + "}"); break;
	}
}

void threadMain(void *)
{
	const bool net = nxNetAcquire() != 0;
	std::fprintf(stderr, "[nx:online] hilo de red (%s)\n", net ? "con red" : "SIN red");
	u64 lastPoll = 0, lastList = 0;
	const u64 freq = armGetSystemTickFreq();
	while (!g_quit.load())
	{
		Cmd c;
		bool have = false;
		{
			std::unique_lock<std::mutex> lock(g_mx);
			g_cv.wait_for(lock, std::chrono::milliseconds(200), [] { return !g_queue.empty() || g_quit.load(); });
			if (g_quit.load())
				break;
			if (!g_queue.empty())
			{
				c = std::move(g_queue.front());
				g_queue.pop_front();
				have = true;
			}
		}
		if (!net)
		{
			if (have)
			{
				std::lock_guard<std::mutex> lock(g_mx);
				if (g_snap.phase == Phase::Busy)
					g_snap.phase = Phase::Idle;
				g_snap.connecting = false;
				setError("offline");
			}
			continue;
		}
		const u64 now = armGetSystemTick();
		if (!g_helloDone)
		{
			if (!have && now - lastPoll < freq * 3)
				continue;
			lastPoll = now;
			g_helloDone = hello();
			if (!g_helloDone)
			{
				if (have && c.op != Op::Hello)
				{
					std::lock_guard<std::mutex> lock(g_mx);
					if (g_snap.phase == Phase::Busy)
						g_snap.phase = Phase::Idle;
				}
				continue;
			}
			if (have && c.op == Op::Hello)
				continue;
		}
		if (have)
		{
			exec(c);
			lastPoll = armGetSystemTick();
			continue;
		}
		Phase phase;
		std::string room;
		{
			std::lock_guard<std::mutex> lock(g_mx);
			phase = g_snap.phase;
			room = g_snap.room.id;
		}
		if (!g_active.load())
			continue;
		if (phase == Phase::InRoom && now - lastPoll >= freq)
		{
			lastPoll = now;
			Cmd poll;
			poll.op = Op::SetPlayer; // solo para el epoch
			poll.epoch = g_epoch.load();
			Reply r = rpc("ctr_room_state", authBody(false) + ",\"p_room\":" + jsonEscape(room) + "}");
			roomReply(&poll, r);
		}
		else if (phase == Phase::Idle && g_browsing.load() && now - lastList >= freq * 4)
		{
			lastList = now;
			listRooms();
		}
	}
	if (g_curl)
	{
		curl_easy_cleanup(g_curl);
		g_curl = nullptr;
	}
	if (g_headers)
	{
		curl_slist_free_all(g_headers);
		g_headers = nullptr;
	}
	if (net)
		nxNetRelease();
}

// ================================================================================================ demostración sin red
// Para ver las pantallas sin servidor: salas y jugadores inventados, todo en local.
const char *const kDemoNames[] = {"ALEX", "MARTA", "DIEGO", "LUCIA", "PABLO", "SOFIA", "HUGO"};

void demoRooms()
{
	g_snap.numRooms = 0;
	struct D
	{
		const char *name, *host;
		bool quick, locked;
		int track, laps, max, count;
		const char *state;
	} d[] = {
	    {"PARTIDA RAPIDA K7Q2M", "MARTA", true, false, 0, 3, 8, 5, "lobby"},
	    {"SALA DE LOS VIERNES", "DIEGO", false, true, 13, 5, 6, 3, "lobby"},
	    {"PARTIDA RAPIDA Z9WX4", "HUGO", true, false, 7, 3, 8, 8, "racing"},
	    {"TORNEO CLASE B", "LUCIA", false, true, 16, 7, 4, 2, "lobby"},
	};
	for (const D &x : d)
	{
		nxo::Room &r = g_snap.rooms[g_snap.numRooms++];
		r = nxo::Room{};
		std::snprintf(r.id, sizeof r.id, "demo-%d", g_snap.numRooms);
		std::snprintf(r.name, sizeof r.name, "%s", x.name);
		std::snprintf(r.hostName, sizeof r.hostName, "%s", x.host);
		std::snprintf(r.state, sizeof r.state, "%s", x.state);
		std::snprintf(r.code, sizeof r.code, "DEMO%d", g_snap.numRooms);
		r.quick = x.quick;
		r.locked = x.locked;
		r.track = x.track;
		r.laps = x.laps;
		r.maxPlayers = x.max;
		r.count = x.count;
		r.startIn = -1;
	}
	g_snap.roomsLoaded = true;
	++g_snap.roomsSerial;
}

void demoEnter(bool quick, const char *name, int track, int laps, int maxPlayers, int bots, bool youHost)
{
	nxo::Room &r = g_snap.room;
	r = nxo::Room{};
	std::snprintf(r.id, sizeof r.id, "demo-room");
	std::snprintf(r.code, sizeof r.code, "DEMO");
	std::snprintf(r.name, sizeof r.name, "%s", name);
	std::snprintf(r.state, sizeof r.state, "lobby");
	r.quick = quick;
	r.locked = !quick;
	r.track = track;
	r.laps = laps;
	r.maxPlayers = maxPlayers;
	r.startIn = -1;
	g_snap.numPlayers = 0;
	const int you = youHost ? 0 : std::min(bots, maxPlayers - 1);
	for (int s = 0; s <= bots && s < maxPlayers; ++s)
	{
		nxo::Player &p = g_snap.players[g_snap.numPlayers++];
		p = nxo::Player{};
		p.slot = s;
		p.you = s == you;
		p.host = s == 0;
		p.character = s;
		p.ready = !p.you && (s % 3 != 2);
		std::snprintf(p.name, sizeof p.name, "%s", p.you ? g_name.c_str() : kDemoNames[(s + (you <= s ? 0 : 1)) % 7]);
		if (p.you)
			g_snap.youIndex = g_snap.numPlayers - 1;
	}
	r.count = g_snap.numPlayers;
	g_snap.phase = Phase::InRoom;
	++g_snap.roomSerial;
}

} // namespace

// ================================================================================================ interfaz
namespace nxo
{

void init()
{
	if (g_inited)
		return;
	g_inited = true;
	if (FILE *f = std::fopen(kIni, "r"))
	{
		char line[512];
		while (std::fgets(line, sizeof line, f))
		{
			char *eq = std::strchr(line, '=');
			if (line[0] == '#' || !eq)
				continue;
			*eq = 0;
			const std::string k = trimmed(line), v = trimmed(eq + 1);
			if (k == "url" && !v.empty())
				g_url = v;
			else if (k == "key" && !v.empty())
				g_key = v;
			else if (k == "id")
				g_id = v;
			else if (k == "secret")
				g_secret = v;
			else if (k == "nombre")
				g_name = v;
		}
		std::fclose(f);
	}
	bool save = false;
	if (g_id.size() != 36 || g_secret.size() < 32)
	{
		g_id = newUuid();
		u8 b[24];
		randomGet(b, sizeof b);
		g_secret = hex(b, sizeof b);
		save = true;
		std::fprintf(stderr, "[nx:online] identidad nueva\n");
	}
	if (g_name.empty())
	{
		g_name = consoleNickname();
		save = true;
	}
	if (save)
		saveIni();
	g_snap.phase = configured() ? Phase::Idle : Phase::Unconfigured;
	g_snap.youIndex = -1;
	std::fprintf(stderr, "[nx:online] %s, jugador %s\n", configured() ? "servidor configurado" : "SIN servidor (online.ini)", g_name.c_str());
}

bool configured() { return g_url.rfind("https://", 0) == 0 && g_key.size() > 20; }

void begin(bool demo)
{
	init();
	std::lock_guard<std::mutex> lock(g_mx);
	g_demo = demo;
	g_snap.demo = demo;
	g_snap.error[0] = 0;
	g_snap.leftReason[0] = 0;
	g_active = true;
	if (demo)
	{
		g_snap.phase = Phase::Idle;
		g_snap.online = true;
		g_snap.connecting = false;
		return;
	}
	if (!configured())
	{
		g_snap.phase = Phase::Unconfigured;
		return;
	}
	if (g_snap.phase == Phase::Unconfigured)
		g_snap.phase = Phase::Idle;
	if (!g_threadLive)
	{
		g_snap.connecting = true;
		g_quit = false;
		Result rc = threadCreate(&g_thread, threadMain, nullptr, nullptr, 0x40000, 0x2C, 2);
		if (R_SUCCEEDED(rc))
		{
			rc = threadStart(&g_thread);
			if (R_FAILED(rc))
				threadClose(&g_thread);
		}
		std::fprintf(stderr, "[nx:online] hilo de red: rc 0x%x\n", (unsigned)rc);
		if (R_FAILED(rc))
		{
			g_snap.connecting = false;
			setError("offline");
			return;
		}
		g_threadLive = true;
		Cmd c;
		c.op = Op::Hello;
		c.epoch = g_epoch.load();
		g_queue.push_back(c);
		g_cv.notify_one();
	}
}

void end()
{
	leaveRoom();
	g_browsing = false;
	g_active = false;
}

void shutdown()
{
	if (!g_threadLive)
		return;
	g_quit = true;
	g_cv.notify_all();
	if (R_SUCCEEDED(waitSingleHandle(g_thread.handle, 3'000'000'000ull)))
		threadClose(&g_thread);
	else
		std::fprintf(stderr, "[nx:online] el hilo de red no terminó a tiempo: se deja\n");
	g_threadLive = false;
}

void snapshot(Snapshot *out)
{
	std::lock_guard<std::mutex> lock(g_mx);
	*out = g_snap;
	if (out->phase == Phase::InRoom && out->room.startIn >= 0)
	{
		const float gone = float(double(armGetSystemTick() - g_startTick) / double(armGetSystemTickFreq()));
		out->room.startIn = std::max(0.f, out->room.startIn - gone);
	}
}

const char *playerName() { return g_name.c_str(); }

void setPlayerName(const char *name)
{
	char clipped[17];
	copyUtf8(clipped, sizeof clipped, upperAscii(trimmed(name)));
	if (!clipped[0])
		return;
	{
		std::lock_guard<std::mutex> lock(g_mx);
		g_name = clipped;
	}
	saveIni();
	std::fprintf(stderr, "[nx:online] nombre: %s\n", clipped);
}

void refreshRooms()
{
	g_browsing = true;
	if (g_demo)
	{
		std::lock_guard<std::mutex> lock(g_mx);
		demoRooms();
		return;
	}
	if (!configured())
		return;
	Cmd c;
	c.op = Op::Rooms;
	push(c);
}

void quickMatch()
{
	g_browsing = false;
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_demo)
	{
		demoEnter(true, "PARTIDA RAPIDA DEMO", 0, 3, 8, 4, false);
		return;
	}
	if (!configured())
		return;
	g_snap.phase = Phase::Busy;
	g_snap.error[0] = 0;
	Cmd c;
	c.op = Op::Quick;
	c.epoch = g_epoch.load();
	g_queue.push_back(c);
	g_cv.notify_one();
}

void createRoom(const char *name, const char *password, int track, int laps, int maxPlayers)
{
	g_browsing = false;
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_demo)
	{
		demoEnter(false, name && name[0] ? name : "SALA DEMO", track, laps, maxPlayers, std::min(2, maxPlayers - 1), true);
		return;
	}
	if (!configured())
		return;
	g_snap.phase = Phase::Busy;
	g_snap.error[0] = 0;
	Cmd c;
	c.op = Op::Create;
	c.epoch = g_epoch.load();
	c.a = name ? name : "";
	c.b = password ? password : "";
	c.i0 = track;
	c.i1 = laps;
	c.i2 = maxPlayers;
	g_queue.push_back(c);
	g_cv.notify_one();
}

void joinRoom(const char *roomId, const char *password)
{
	g_browsing = false;
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_demo)
	{
		for (int i = 0; i < g_snap.numRooms; ++i)
			if (!std::strcmp(g_snap.rooms[i].id, roomId))
			{
				const Room r = g_snap.rooms[i];
				demoEnter(r.quick, r.name, r.track, r.laps, r.maxPlayers, std::min(r.count, r.maxPlayers - 1), false);
				return;
			}
		return;
	}
	if (!configured())
		return;
	g_snap.phase = Phase::Busy;
	g_snap.error[0] = 0;
	Cmd c;
	c.op = Op::Join;
	c.epoch = g_epoch.load();
	c.room = roomId;
	c.b = password ? password : "";
	g_queue.push_back(c);
	g_cv.notify_one();
}

void setPlayer(int character, bool ready)
{
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_snap.phase != Phase::InRoom || g_snap.youIndex < 0)
		return;
	// Se ve al momento; el servidor lo confirma (o lo corrige si el personaje ya era de otro).
	Player &you = g_snap.players[g_snap.youIndex];
	you.character = character;
	you.ready = ready;
	if (g_demo)
	{
		if (g_snap.room.quick)
		{
			bool all = g_snap.numPlayers >= 2;
			for (int i = 0; i < g_snap.numPlayers; ++i)
				all = all && g_snap.players[i].ready;
			if (all)
			{
				std::snprintf(g_snap.room.state, sizeof g_snap.room.state, "starting");
				g_snap.room.startIn = 5.f;
				g_startTick = armGetSystemTick();
			}
		}
		++g_snap.roomSerial;
		return;
	}
	Cmd c;
	c.op = Op::SetPlayer;
	c.epoch = g_epoch.load();
	c.room = g_snap.room.id;
	c.i0 = character;
	c.flag = ready;
	g_queue.push_back(c);
	g_cv.notify_one();
}

void hostSettings(int track, int laps, int maxPlayers)
{
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_snap.phase != Phase::InRoom)
		return;
	g_snap.room.track = track;
	g_snap.room.laps = laps;
	g_snap.room.maxPlayers = maxPlayers;
	for (int i = 0; i < g_snap.numPlayers; ++i)
		g_snap.players[i].ready = false;
	if (g_demo)
	{
		++g_snap.roomSerial;
		return;
	}
	Cmd c;
	c.op = Op::Host;
	c.epoch = g_epoch.load();
	c.room = g_snap.room.id;
	c.i0 = track;
	c.i1 = laps;
	c.i2 = maxPlayers;
	g_queue.push_back(c);
	g_cv.notify_one();
}

void startRace()
{
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_snap.phase != Phase::InRoom)
		return;
	if (g_demo)
	{
		for (int i = 0; i < g_snap.numPlayers; ++i)
			g_snap.players[i].ready = true;
		std::snprintf(g_snap.room.state, sizeof g_snap.room.state, "starting");
		g_snap.room.startIn = 5.f;
		g_startTick = armGetSystemTick();
		++g_snap.roomSerial;
		return;
	}
	Cmd c;
	c.op = Op::Start;
	c.epoch = g_epoch.load();
	c.room = g_snap.room.id;
	g_queue.push_back(c);
	g_cv.notify_one();
}

void cancelStart()
{
	std::lock_guard<std::mutex> lock(g_mx);
	if (g_snap.phase != Phase::InRoom)
		return;
	std::snprintf(g_snap.room.state, sizeof g_snap.room.state, "lobby");
	g_snap.room.startIn = -1;
	for (int i = 0; i < g_snap.numPlayers; ++i)
		g_snap.players[i].ready = false;
	if (g_demo)
	{
		++g_snap.roomSerial;
		return;
	}
	Cmd c;
	c.op = Op::Cancel;
	c.epoch = g_epoch.load();
	c.room = g_snap.room.id;
	g_queue.push_back(c);
	g_cv.notify_one();
}

void leaveRoom()
{
	std::lock_guard<std::mutex> lock(g_mx);
	const bool inside = g_snap.phase == Phase::InRoom || g_snap.phase == Phase::Busy;
	g_epoch.fetch_add(1);
	// Lo que quedaba por enviar de la sala ya no vale.
	g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(), [](const Cmd &c) { return c.op != Op::Hello && c.op != Op::Rooms; }),
	              g_queue.end());
	if (g_snap.phase != Phase::Unconfigured)
		g_snap.phase = Phase::Idle;
	g_snap.numPlayers = 0;
	g_snap.youIndex = -1;
	if (!inside || g_demo || !g_threadLive)
		return;
	Cmd c;
	c.op = Op::Leave;
	c.epoch = g_epoch.load();
	g_queue.push_back(c);
	g_cv.notify_one();
	std::fprintf(stderr, "[nx:online] salir de la sala\n");
}

} // namespace nxo

// ================================================================================================ puente con el juego
// MM_Online.c se compila dentro del juego (C++ con las cabeceras del PS1): solo ve estas funciones en C.
extern "C" int nxMenuEnglish(void);

namespace
{
void viewRoom(const nxo::Room &in, NxOnRoom &out)
{
	std::memcpy(out.id, in.id, sizeof out.id);
	std::memcpy(out.code, in.code, sizeof out.code);
	std::memcpy(out.name, in.name, sizeof out.name);
	std::memcpy(out.hostName, in.hostName, sizeof out.hostName);
	out.quick = in.quick;
	out.locked = in.locked;
	out.track = in.track;
	out.laps = in.laps;
	out.maxPlayers = in.maxPlayers;
	out.count = in.count;
	std::memcpy(out.state, in.state, sizeof out.state);
	out.startIn = in.startIn;
}
nxo::Snapshot g_bridge; // grande (40 salas): fuera de la pila del juego
} // namespace

extern "C" {

void nxOnline_Begin(int demo)
{
	nxo::init();
	nxo::begin(demo != 0);
	std::fprintf(stderr, "[nx:online] pantallas abiertas%s\n", demo ? " (demostración)" : "");
}

void nxOnline_End(void)
{
	nxo::end();
	std::fprintf(stderr, "[nx:online] pantallas cerradas\n");
}

void nxOnline_View(struct NxOnView *out)
{
	nxo::snapshot(&g_bridge);
	const nxo::Snapshot &s = g_bridge;
	switch (s.phase)
	{
	case nxo::Phase::Unconfigured: out->phase = NXON_UNCONFIGURED; break;
	case nxo::Phase::Idle: out->phase = NXON_IDLE; break;
	case nxo::Phase::Busy: out->phase = NXON_BUSY; break;
	case nxo::Phase::InRoom: out->phase = NXON_INROOM; break;
	}
	out->demo = s.demo;
	out->connecting = s.connecting;
	out->online = s.online;
	viewRoom(s.room, out->room);
	out->numPlayers = std::min(s.numPlayers, (int)NXON_MAX_PLAYERS);
	for (int i = 0; i < out->numPlayers; ++i)
	{
		const nxo::Player &p = s.players[i];
		NxOnPlayer &o = out->players[i];
		o.slot = p.slot;
		std::memcpy(o.name, p.name, sizeof o.name);
		o.character = p.character;
		o.ready = p.ready;
		o.host = p.host;
		o.you = p.you;
	}
	out->youIndex = s.youIndex;
	out->numRooms = std::min(s.numRooms, (int)NXON_MAX_ROOMS);
	for (int i = 0; i < out->numRooms; ++i)
		viewRoom(s.rooms[i], out->rooms[i]);
	out->roomsLoaded = s.roomsLoaded;
	out->roomsSerial = s.roomsSerial;
	out->roomSerial = s.roomSerial;
	std::memcpy(out->error, s.error, sizeof out->error);
	out->errorSerial = s.errorSerial;
	std::memcpy(out->leftReason, s.leftReason, sizeof out->leftReason);
}

int nxOnline_English(void) { return nxMenuEnglish(); }
const char *nxOnline_Name(void) { return nxo::playerName(); }
void nxOnline_SetName(const char *name) { nxo::setPlayerName(name); }
void nxOnline_Refresh(void) { nxo::refreshRooms(); }
void nxOnline_Quick(void) { nxo::quickMatch(); }
void nxOnline_Create(const char *name, const char *password, int track, int laps, int maxPlayers)
{
	nxo::createRoom(name, password, track, laps, maxPlayers);
}
void nxOnline_Join(const char *roomId, const char *password) { nxo::joinRoom(roomId, password); }
void nxOnline_SetPlayer(int character, int ready) { nxo::setPlayer(character, ready != 0); }
void nxOnline_Host(int track, int laps, int maxPlayers) { nxo::hostSettings(track, laps, maxPlayers); }
void nxOnline_Start(void) { nxo::startRace(); }
void nxOnline_Cancel(void) { nxo::cancelStart(); }
void nxOnline_Leave(void) { nxo::leaveRoom(); }

} // extern "C"
