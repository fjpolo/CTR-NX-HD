// CTR-NX: actualizador automático (nx_update.h). Adaptado del de REO-NX (switch/ui/nx_update.cpp): misma verificación,
// pero sin pantalla de inicio: busca en segundo plano mientras el juego arranca y se maneja desde el menú del port.
#include "nx_update.h"

#include <curl/curl.h>
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifndef CTR_NX_ROOT
#define CTR_NX_ROOT "sdmc:/switch/ctr-nx"
#endif
#ifndef CTR_NX_VERSION
#define CTR_NX_VERSION "0.0.0"
#endif

namespace
{
constexpr const char *kUpdateProject = "https://gitlab.com/api/v4/projects/alexyt2021es%2FCTR-NX";
constexpr const char *kUpdatePackage = "ctr-nx";
constexpr const char *kInfoMagic = "CTRNXUP1";
// En todo NRO que este actualizador pueda instalar (y en ningún otro archivo): la descarga tiene que llevarla.
extern const char kUpdaterMarker[];
const char kUpdaterMarker[] = "CTRNX-UPDATER-1";
constexpr uint64_t kMaxNro = 64ull << 20; // una descarga mayor se rechaza

// "1.0" o "1.2.3" (se admite una v delante; el tercer número que falte es 0); estable: nada detrás, si no puede seguir
// un "-sufijo" ("0.1.6-test").
bool parseVersion(const char *s, unsigned out[3], bool stable)
{
	if (!s)
		return false;
	if (*s == 'v' || *s == 'V')
		++s;
	out[0] = out[1] = out[2] = 0;
	for (int i = 0; i < 3; ++i)
	{
		if (!std::isdigit(static_cast<unsigned char>(*s)))
			return false;
		while (std::isdigit(static_cast<unsigned char>(*s)))
		{
			out[i] = out[i] * 10u + static_cast<unsigned>(*s++ - '0');
			if (out[i] > 9999u)
				return false;
		}
		if (i == 2 || *s != '.')
		{
			if (i == 0)
				return false; // un número solo no es una versión
			break;
		}
		++s;
	}
	return *s == 0 || (!stable && (*s == '-' || *s == '+'));
}

// 1: la remota es más nueva que la local, 0: no, -1: ilegible.
int newer(const char *remote, const char *local)
{
	unsigned a[3], b[3];
	if (!parseVersion(remote, a, true) || !parseVersion(local, b, false))
		return -1;
	for (int i = 0; i < 3; ++i)
		if (a[i] != b[i])
			return a[i] > b[i] ? 1 : 0;
	return 0;
}

// tag_name de la release (miembro de primer nivel del JSON de GitLab; lector pequeño y acotado).
bool releaseTag(const std::string &json, std::string &tag)
{
	size_t i = 0, depth = 0;
	const size_t n = json.size();
	const auto stringAt = [&](size_t &p, std::string *out) -> bool {
		if (p >= n || json[p] != '"')
			return false;
		for (++p; p < n; ++p)
		{
			const char c = json[p];
			if (c == '\\')
			{
				if (++p >= n)
					return false;
				if (out)
					out->push_back('?');
				continue;
			}
			if (c == '"')
			{
				++p;
				return true;
			}
			if (out)
				out->push_back(c);
		}
		return false;
	};
	while (i < n)
	{
		const char c = json[i];
		if (c == '{' || c == '[')
			++depth, ++i;
		else if (c == '}' || c == ']')
			--depth, ++i;
		else if (c == '"')
		{
			std::string key;
			const bool topKey = depth == 1;
			if (!stringAt(i, &key))
				return false;
			size_t p = i;
			while (p < n && std::isspace(static_cast<unsigned char>(json[p])))
				++p;
			if (topKey && key == "tag_name" && p < n && json[p] == ':')
			{
				++p;
				while (p < n && std::isspace(static_cast<unsigned char>(json[p])))
					++p;
				tag.clear();
				return stringAt(p, &tag) && tag.size() < 16;
			}
		}
		else
			++i;
	}
	return false;
}

// La versión que un NRO lleva en su NACP (datos de control de la sección de recursos, versión visible en 0x3060).
bool nroVersion(const std::string &path, std::string &version)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	const auto le32 = [](const unsigned char *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
	unsigned char head[32], asset[56];
	char text[17] = {};
	bool ok = false;
	if (std::fseek(f, 0, SEEK_END) == 0)
	{
		const long end = std::ftell(f);
		if (end > 0x80 && std::fseek(f, 0, SEEK_SET) == 0 && std::fread(head, 1, 32, f) == 32 && std::memcmp(head + 16, "NRO0", 4) == 0)
		{
			const uint64_t base = le32(head + 24);
			if (base + 56 <= uint64_t(end) && std::fseek(f, long(base), SEEK_SET) == 0 && std::fread(asset, 1, 56, f) == 56 &&
			    std::memcmp(asset, "ASET", 4) == 0)
			{
				const uint64_t offset = le32(asset + 24) | (uint64_t(le32(asset + 28)) << 32);
				const uint64_t length = le32(asset + 32) | (uint64_t(le32(asset + 36)) << 32);
				if (offset >= 56 && length >= 0x4000 && base + offset + 0x3070 <= uint64_t(end) &&
				    std::fseek(f, long(base + offset + 0x3060), SEEK_SET) == 0 && std::fread(text, 1, 16, f) == 16 && std::memchr(text, 0, 16))
				{
					unsigned parts[3];
					ok = parseVersion(text, parts, false);
				}
			}
		}
	}
	std::fclose(f);
	if (ok)
		version = text;
	return ok;
}

// SHA-256 (hex en minúsculas) y tamaño del archivo.
bool hashFile(const std::string &path, std::string &hex, uint64_t &size)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	Sha256Context ctx;
	sha256ContextCreate(&ctx);
	std::vector<unsigned char> buffer(1 << 16);
	size = 0;
	size_t n;
	while ((n = std::fread(buffer.data(), 1, buffer.size(), f)) > 0)
	{
		sha256ContextUpdate(&ctx, buffer.data(), n);
		size += n;
	}
	const bool ok = !std::ferror(f);
	std::fclose(f);
	unsigned char digest[32];
	sha256ContextGetHash(&ctx, digest);
	char text[65];
	for (int i = 0; i < 32; ++i)
		std::snprintf(text + i * 2, 3, "%02x", digest[i]);
	hex = text;
	return ok;
}

bool fileHolds(const std::string &path, const char *marker)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	const size_t m = std::strlen(marker);
	std::vector<unsigned char> buffer((1 << 16) + m);
	size_t carry = 0, n;
	bool found = false;
	while (!found && (n = std::fread(buffer.data() + carry, 1, 1 << 16, f)) > 0)
	{
		const size_t size = carry + n;
		for (size_t i = 0; i + m <= size; ++i)
			if (std::memcmp(buffer.data() + i, marker, m) == 0)
			{
				found = true;
				break;
			}
		carry = std::min(size, m - 1);
		std::memmove(buffer.data(), buffer.data() + size - carry, carry);
	}
	std::fclose(f);
	return found;
}

// ------------------------------------------------------------------------------------------------ estado
enum class Phase
{
	Idle,        // sin empezar (o no se puede reemplazar el NRO)
	Checking,
	Current,     // esta es la última
	Unpublished, // el proyecto no tiene versiones (todavía)
	Offline,     // sin respuesta
	Available,   // hay una más nueva: espera al jugador
	Downloading,
	Verifying,
	Installed,   // instalada: se abre al salir
	Failed,
};

struct Phrase
{
	const char *es, *en;
};
// Cortas: caben en la fila del menú junto a "· A: REINTENTAR".
constexpr Phrase kNoRelease{"VERSIÓN ILEGIBLE", "UNREADABLE VERSION"};
constexpr Phrase kCancelled{"CANCELADA", "CANCELLED"};
constexpr Phrase kNoInfo{"SIN DATOS DE LA VERSIÓN", "NO VERSION DATA"};
constexpr Phrase kBadInfo{"DATOS NO VÁLIDOS", "INVALID DATA"};
constexpr Phrase kNoWrite{"NO SE PUEDE ESCRIBIR LA SD", "CANNOT WRITE THE SD"};
constexpr Phrase kUnfinished{"DESCARGA INCOMPLETA", "DOWNLOAD INCOMPLETE"};
constexpr Phrase kBadDownload{"NO PASÓ LA VERIFICACIÓN", "FAILED VERIFICATION"};
constexpr Phrase kNotReplaced{"NO SE PUDO REEMPLAZAR", "COULD NOT REPLACE"};

std::atomic<Phase> g_phase{Phase::Idle};
std::atomic<bool> g_cancel{false}, g_download{false}, g_started{false}, g_replaceable{false}, g_nextLoad{false};
std::atomic<uint64_t> g_done{0}, g_total{0};
std::atomic<uint64_t> g_toastUntil{0};
std::mutex g_mutex;
std::string g_latest;                // bajo g_mutex
const Phrase *g_detail = nullptr;    // bajo g_mutex
std::string g_nroPath;
std::atomic<u64> g_checkStart{0};
Thread g_thread;
bool g_threadLive = false;

void toast(double seconds) { g_toastUntil.store(armGetSystemTick() + u64(seconds * double(armGetSystemTickFreq()))); }

void fail(const Phrase &what)
{
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_detail = &what;
	}
	g_phase.store(Phase::Failed);
	std::fprintf(stderr, "[nx:update] fallo: %s\n", what.es);
}

struct Sink
{
	std::string *text;
	FILE *file;
	uint64_t limit, written;
};

size_t sinkWrite(char *data, size_t size, size_t count, void *user)
{
	Sink &s = *static_cast<Sink *>(user);
	const size_t n = size * count;
	if (s.written + n > s.limit)
		return 0;
	if (s.file ? std::fwrite(data, 1, n, s.file) != n : (s.text->append(data, n), false))
		return 0;
	s.written += n;
	return n;
}

int sinkProgress(void *user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
{
	Sink &s = *static_cast<Sink *>(user);
	if (s.file)
	{
		g_done.store(uint64_t(now), std::memory_order_relaxed);
		if (total > 0)
			g_total.store(uint64_t(total), std::memory_order_relaxed);
	}
	return g_cancel.load(std::memory_order_relaxed) ? 1 : 0;
}

// GET por HTTPS a texto o a archivo (certificados verificados, redirecciones solo HTTPS); el estado HTTP.
bool get(const std::string &url, std::string *text, FILE *file, uint64_t limit, long seconds, long &http)
{
	http = 0;
	CURL *c = curl_easy_init();
	if (!c)
		return false;
	Sink sink{text, file, limit, 0};
	curl_easy_setopt(c, CURLOPT_URL, url.c_str());
	curl_easy_setopt(c, CURLOPT_USERAGENT, "CTR-NX-auto-update/1");
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 3L);
	curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTPS)); // (curl 7.69: sin CURLOPT_PROTOCOLS_STR)
	curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTPS));
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, seconds);
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 15L);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sinkWrite);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
	curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, sinkProgress);
	curl_easy_setopt(c, CURLOPT_XFERINFODATA, &sink);
	const CURLcode rc = curl_easy_perform(c);
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
	curl_easy_cleanup(c);
	if (rc != CURLE_OK)
		std::fprintf(stderr, "[nx:update] %s: %s (HTTP %ld)\n", url.c_str(), curl_easy_strerror(rc), http);
	return rc == CURLE_OK && http == 200;
}

void work()
{
	const std::string stage = CTR_NX_ROOT "/.update", part = stage + "/ctr-nx.nro.part";
	std::remove(part.c_str()); // una descarga interrumpida de un arranque anterior

	// La última release.
	std::string json, tag;
	long http = 0;
	g_phase.store(Phase::Checking);
	if (!get(std::string(kUpdateProject) + "/releases/permalink/latest", &json, nullptr, 64 << 10, 12, http))
	{
		g_phase.store(http == 404 ? Phase::Unpublished : Phase::Offline);
		std::fprintf(stderr, "[nx:update] %s\n", http == 404 ? "sin versiones publicadas" : "sin conexión");
		return;
	}
	if (!releaseTag(json, tag) || newer(tag.c_str(), CTR_NX_VERSION) < 0)
	{
		fail(kNoRelease);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_latest = tag;
	}
	if (newer(tag.c_str(), CTR_NX_VERSION) != 1)
	{
		g_phase.store(Phase::Current);
		std::fprintf(stderr, "[nx:update] al día (publicada %s)\n", tag.c_str());
		return;
	}
	g_phase.store(Phase::Available);
	toast(8.0);
	std::fprintf(stderr, "[nx:update] versión nueva %s (instalada %s): se ofrece en el menú\n", tag.c_str(), CTR_NX_VERSION);
	// La respuesta del jugador (menú del port): descargar o salir del juego.
	while (!g_download.load() && !g_cancel.load())
		svcSleepThread(50'000'000);
	if (g_cancel.load())
		return;

	g_phase.store(Phase::Downloading);
	g_done.store(0);
	g_total.store(0);
	const std::string base = std::string(kUpdateProject) + "/packages/generic/" + kUpdatePackage + "/" + tag + "/";
	std::string info;
	if (!get(base + "update-info.txt", &info, nullptr, 1024, 12, http))
	{
		fail(g_cancel.load() ? kCancelled : kNoInfo);
		return;
	}
	char magic[16] = {}, infoTag[16] = {}, hash[65] = {}, extra = 0;
	unsigned long long size = 0;
	if (std::sscanf(info.c_str(), "%15s %15s %llu %64s %c", magic, infoTag, &size, hash, &extra) != 4 || std::strcmp(magic, kInfoMagic) != 0 ||
	    tag != infoTag || size == 0 || size > kMaxNro || std::strlen(hash) != 64)
	{
		fail(kBadInfo);
		return;
	}
	g_total.store(size);
	mkdir(stage.c_str(), 0777);
	FILE *f = std::fopen(part.c_str(), "wb");
	if (!f)
	{
		fail(kNoWrite);
		return;
	}
	bool ok = get(base + "ctr-nx.nro", nullptr, f, size, 600, http);
	if (std::fflush(f) != 0 || fsync(fileno(f)) != 0)
		ok = false;
	if (std::fclose(f) != 0)
		ok = false;
	if (!ok)
	{
		std::remove(part.c_str());
		fail(g_cancel.load() ? kCancelled : kUnfinished);
		return;
	}

	// La descarga: tamaño y hash, la marca del actualizador, la versión del propio NRO (la de la release).
	g_phase.store(Phase::Verifying);
	std::string got, nroTag;
	uint64_t gotSize = 0;
	if (!hashFile(part, got, gotSize) || gotSize != size || got != hash || !fileHolds(part, kUpdaterMarker) || !nroVersion(part, nroTag) ||
	    newer(tag.c_str(), nroTag.c_str()) != 0 || newer(nroTag.c_str(), tag.c_str()) == 1)
	{
		std::remove(part.c_str());
		fail(kBadDownload);
		return;
	}

	// Instalación: el NRO viejo fuera y el verificado en su sitio (el que corre ya está en memoria), comprobado allí.
	std::string checkHash;
	uint64_t checkSize = 0;
	ok = std::remove(g_nroPath.c_str()) == 0 && std::rename(part.c_str(), g_nroPath.c_str()) == 0;
	ok = ok && hashFile(g_nroPath, checkHash, checkSize) && checkHash == got && checkSize == gotSize;
	std::fprintf(stderr, "[nx:update] instalando %s en %s: %s\n", tag.c_str(), g_nroPath.c_str(), ok ? "hecho" : "FALLO");
	rmdir(stage.c_str());
	if (!ok)
	{
		fail(kNotReplaced);
		return;
	}
	// hbloader abre el NRO nuevo al salir del juego (si no, se abre a mano desde hbmenu).
	g_nextLoad.store(R_SUCCEEDED(envSetNextLoad(g_nroPath.c_str(), g_nroPath.c_str())));
	g_phase.store(Phase::Installed);
	toast(8.0);
}

void threadMain(void *)
{
	std::fprintf(stderr, "[nx:update] hilo en marcha: comprobando la conexión\n");
	// Sin conexión a internet (modo avión, sin wifi) no se toca la red: getaddrinfo podría tardar mucho.
	{
		bool online = false;
		Result rc = nifmInitialize(NifmServiceType_User);
		if (R_SUCCEEDED(rc))
		{
			NifmInternetConnectionType type;
			u32 strength = 0;
			NifmInternetConnectionStatus status;
			rc = nifmGetInternetConnectionStatus(&type, &strength, &status);
			online = R_SUCCEEDED(rc) && status == NifmInternetConnectionStatus_Connected;
			nifmExit();
		}
		std::fprintf(stderr, "[nx:update] conexión: %s (rc 0x%x)\n", online ? "sí" : "no", (unsigned)rc);
		if (!online)
		{
			g_phase.store(Phase::Offline);
			return;
		}
	}
	const Result sockRc = socketInitializeDefault();
	const bool sockets = R_SUCCEEDED(sockRc);
	std::fprintf(stderr, "[nx:update] sockets rc 0x%x\n", (unsigned)sockRc);
	const bool curl = sockets && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
	if (curl)
		work();
	else
	{
		g_phase.store(Phase::Offline);
		std::fprintf(stderr, "[nx:update] sin red (sockets %d)\n", sockets ? 1 : 0);
	}
	if (curl)
		curl_global_cleanup();
	if (sockets)
		socketExit();
}

bool launch()
{
	g_cancel.store(false);
	g_download.store(false);
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_detail = nullptr;
	}
	g_phase.store(Phase::Checking);
	g_checkStart.store(armGetSystemTick());
	// Núcleo 2 (disco, vigía y registro: reparto BT3/BT4); pila de libnx (curl + TLS piden holgura).
	Result rc = threadCreate(&g_thread, threadMain, nullptr, nullptr, 0x40000, 0x2C, 2);
	if (R_SUCCEEDED(rc))
	{
		rc = threadStart(&g_thread);
		if (R_FAILED(rc))
			threadClose(&g_thread);
	}
	std::fprintf(stderr, "[nx:update] hilo de búsqueda: rc 0x%x\n", (unsigned)rc);
	if (R_FAILED(rc))
	{
		g_phase.store(Phase::Offline);
		return false;
	}
	g_threadLive = true;
	return true;
}

// Espera al hilo como mucho unos segundos: una búsqueda atascada en la red no bloquea la salida del juego.
void joinThread()
{
	if (g_threadLive)
	{
		if (R_SUCCEEDED(waitSingleHandle(g_thread.handle, 3'000'000'000ull)))
			threadClose(&g_thread);
		else
			std::fprintf(stderr, "[nx:update] el hilo no terminó a tiempo: se deja\n");
		g_threadLive = false;
	}
}

const char *pick(int english, const Phrase &p) { return english ? p.en : p.es; }
} // namespace

extern "C" {

void nxUpdateSetNroPath(const char *path)
{
	g_nroPath = path ? path : "";
	// Solo un NRO abierto desde la carpeta switch de la SD se reemplaza a sí mismo.
	g_replaceable.store(g_nroPath.rfind("sdmc:/switch/", 0) == 0 && g_nroPath.size() > 17 &&
	                    g_nroPath.compare(g_nroPath.size() - 4, 4, ".nro") == 0);
	std::fprintf(stderr, "[nx:update] %s, instalada %s, NRO %s%s\n", kUpdaterMarker, CTR_NX_VERSION, g_nroPath.empty() ? "(sin argv)" : g_nroPath.c_str(),
	             g_replaceable.load() ? "" : " (no reemplazable: sin actualizaciones)");
}

void nxUpdateStart(void)
{
	if (g_started.exchange(true))
		return;
	if (!g_replaceable.load())
		return;
	launch();
}

void nxUpdateStop(void)
{
	g_cancel.store(true);
	joinThread();
	std::remove(CTR_NX_ROOT "/.update/ctr-nx.nro.part");
	rmdir(CTR_NX_ROOT "/.update");
}

int nxUpdatePhase(void)
{
	if (!g_replaceable.load())
		return NX_UPDATE_PHASE_UNAVAILABLE;
	const Phase ph = g_phase.load();
	if (ph == Phase::Checking && armGetSystemTick() - g_checkStart.load() > 15 * armGetSystemTickFreq())
		return NX_UPDATE_PHASE_TIMEOUT;
	switch (ph)
	{
	case Phase::Idle: return NX_UPDATE_PHASE_IDLE;
	case Phase::Checking: return NX_UPDATE_PHASE_CHECKING;
	case Phase::Current: return NX_UPDATE_PHASE_CURRENT;
	case Phase::Unpublished: return NX_UPDATE_PHASE_UNPUBLISHED;
	case Phase::Offline: return NX_UPDATE_PHASE_OFFLINE;
	case Phase::Available: return NX_UPDATE_PHASE_AVAILABLE;
	case Phase::Downloading: return NX_UPDATE_PHASE_DOWNLOADING;
	case Phase::Verifying: return NX_UPDATE_PHASE_VERIFYING;
	case Phase::Installed: return NX_UPDATE_PHASE_INSTALLED;
	case Phase::Failed: return NX_UPDATE_PHASE_FAILED;
	}
	return NX_UPDATE_PHASE_IDLE;
}

void nxUpdateLatest(char *text, unsigned size)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	std::snprintf(text, size, "%s", g_latest.c_str());
}

void nxUpdateDetail(int english, char *text, unsigned size)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	std::snprintf(text, size, "%s", g_detail ? pick(english, *g_detail) : "");
}

float nxUpdateProgress(void)
{
	const uint64_t done = g_done.load(), total = g_total.load();
	return total ? float(double(done) / double(total)) : 0.f;
}

void nxUpdateDownload(void)
{
	if (g_phase.load() == Phase::Available)
	{
		std::fprintf(stderr, "[nx:update] el jugador pide la descarga\n");
		g_download.store(true);
	}
}

void nxUpdateCancel(void)
{
	if (g_phase.load() == Phase::Downloading || g_phase.load() == Phase::Available)
		g_cancel.store(true);
}

void nxUpdateRetry(void)
{
	const Phase ph = g_phase.load();
	if (!g_replaceable.load() || ph == Phase::Checking || ph == Phase::Available || ph == Phase::Downloading || ph == Phase::Verifying ||
	    ph == Phase::Installed)
		return;
	joinThread();
	g_started.store(true);
	launch();
}

int nxUpdateStatus(int english, char *text, unsigned size)
{
	std::string latest;
	const Phrase *detail;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		latest = g_latest;
		detail = g_detail;
	}
	if (!g_replaceable.load())
	{
		std::snprintf(text, size, "%s", english ? "NOT AVAILABLE (NRO NOT ON THE SD)" : "NO DISPONIBLE (NRO FUERA DE LA SD)");
		return NX_UPDATE_NONE;
	}
	switch (g_phase.load())
	{
	case Phase::Idle:
		std::snprintf(text, size, "%s", english ? "A: CHECK NOW" : "A: BUSCAR AHORA");
		return NX_UPDATE_RETRY;
	case Phase::Checking:
		std::snprintf(text, size, "%s", english ? "CHECKING..." : "BUSCANDO...");
		return NX_UPDATE_NONE;
	case Phase::Current:
		std::snprintf(text, size, english ? "UP TO DATE (%s)" : "AL DÍA (%s)", latest.c_str());
		return NX_UPDATE_NONE;
	case Phase::Unpublished:
		std::snprintf(text, size, "%s", english ? "NO RELEASES YET · A: RETRY" : "SIN VERSIONES PUBLICADAS · A: REINTENTAR");
		return NX_UPDATE_RETRY;
	case Phase::Offline:
		std::snprintf(text, size, "%s", english ? "NO CONNECTION · A: RETRY" : "SIN CONEXIÓN · A: REINTENTAR");
		return NX_UPDATE_RETRY;
	case Phase::Available:
		std::snprintf(text, size, english ? "NEW %s · A: DOWNLOAD" : "NUEVA %s · A: DESCARGAR", latest.c_str());
		return NX_UPDATE_DOWNLOAD;
	case Phase::Downloading:
	{
		const uint64_t done = g_done.load(), total = g_total.load();
		const int pct = total ? int(done * 100 / total) : 0;
		std::snprintf(text, size, english ? "DOWNLOADING %d %% · A: CANCEL" : "DESCARGANDO %d %% · A: CANCELAR", pct);
		return NX_UPDATE_CANCEL;
	}
	case Phase::Verifying:
		std::snprintf(text, size, "%s", english ? "VERIFYING..." : "VERIFICANDO...");
		return NX_UPDATE_NONE;
	case Phase::Installed:
		std::snprintf(text, size, english ? "%s INSTALLED · A: RESTART" : "%s INSTALADA · A: REINICIAR", latest.c_str());
		return NX_UPDATE_RESTART;
	case Phase::Failed:
		std::snprintf(text, size, "%s %s", detail ? pick(english, *detail) : "", english ? "· A: RETRY" : "· A: REINTENTAR");
		return NX_UPDATE_RETRY;
	}
	text[0] = 0;
	return NX_UPDATE_NONE;
}

int nxUpdateAction(int english)
{
	char text[8];
	switch (nxUpdateStatus(english, text, sizeof text))
	{
	case NX_UPDATE_DOWNLOAD:
		std::fprintf(stderr, "[nx:update] el jugador pide la descarga\n");
		g_download.store(true);
		return 0;
	case NX_UPDATE_CANCEL:
		g_cancel.store(true);
		return 0;
	case NX_UPDATE_RESTART:
		std::fprintf(stderr, "[nx:update] salir para abrir la versión nueva (%s)\n", g_nextLoad.load() ? "hbloader la abre" : "abrir a mano");
		return 1;
	case NX_UPDATE_RETRY:
		joinThread();
		g_started.store(true);
		launch();
		return 0;
	default: return 0;
	}
}

int nxUpdateToast(int english, char *text, unsigned size)
{
	const uint64_t until = g_toastUntil.load();
	if (!until || armGetSystemTick() >= until)
		return 0;
	std::string latest;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		latest = g_latest;
	}
	if (g_phase.load() == Phase::Installed)
		std::snprintf(text, size, english ? "CTR-NX %s installed: it opens when you quit the game" : "CTR-NX %s instalada: se abre al salir del juego",
		              latest.c_str());
	else
		std::snprintf(text, size, english ? "CTR-NX %s available: press − and + to update" : "CTR-NX %s disponible: pulsa − y + para actualizar",
		              latest.c_str());
	return 1;
}

} // extern "C"
