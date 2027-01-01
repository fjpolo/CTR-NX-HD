#include "nx_modern_assets.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <png.h>
#include <sys/stat.h>
#include <zlib.h>

#ifndef CTR_NX_ROOT
#define CTR_NX_ROOT "sdmc:/switch/ctr-nx"
#endif

namespace nxm
{

void ensureDir(const char *path)
{
	mkdir(path, 0777);
}

void ensureModernDirs()
{
	ensureDir(CTR_NX_ROOT "/modern");
	ensureDir(CTR_NX_ROOT "/modern/textures");
	ensureDir(CTR_NX_ROOT "/modern/models");
	ensureDir(CTR_NX_ROOT "/modern/dump");
}

uint64_t makeTexKey(uint16_t tpage, uint16_t clut, uint8_t umin, uint8_t vmin, uint8_t umax, uint8_t vmax)
{
	return (uint64_t(tpage & 0x1FFu) << 48) | (uint64_t(clut) << 32) |
	       (uint64_t(umin) << 24) | (uint64_t(vmin) << 16) |
	       (uint64_t(umax) << 8)  | uint64_t(vmax);
}

void formatTexName(char *out, size_t n, uint16_t tpage, uint16_t clut, uint8_t umin, uint8_t vmin, uint8_t umax, uint8_t vmax)
{
	std::snprintf(out, n, "tex_%04x_%04x_%u_%u_%u_%u.png",
	              (unsigned)(tpage & 0x1FFu), (unsigned)clut,
	              (unsigned)umin, (unsigned)vmin, (unsigned)umax, (unsigned)vmax);
}

bool loadRgbaImage(const char *path, int &w, int &h, std::vector<uint8_t> &rgba)
{
	w = h = 0;
	png_image img{};
	img.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&img, path))
		return false;
	img.format = PNG_FORMAT_RGBA;
	w = (int)img.width;
	h = (int)img.height;
	if (w <= 0 || h <= 0)
	{
		png_image_free(&img);
		return false;
	}
	rgba.resize((size_t)w * (size_t)h * 4);
	if (!png_image_finish_read(&img, nullptr, rgba.data(), 0, nullptr))
	{
		rgba.clear();
		w = h = 0;
		return false;
	}
	return true;
}

static void writeBe32(FILE *f, uint32_t v)
{
	uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
	std::fwrite(b, 1, 4, f);
}

static void writePngChunk(FILE *f, const char type[4], const uint8_t *data, uint32_t len)
{
	writeBe32(f, len);
	std::fwrite(type, 1, 4, f);
	if (len > 0)
		std::fwrite(data, 1, len, f);
	uint32_t crc = (uint32_t)crc32(0, (const Bytef *)type, 4);
	if (len > 0)
		crc = (uint32_t)crc32(crc, (const Bytef *)data, (uInt)len);
	writeBe32(f, crc);
}

bool writeRgbaPng(const char *path, int w, int h, const uint8_t *rgba)
{
	if (w <= 0 || h <= 0 || !rgba)
		return false;
	std::vector<uint8_t> raw((size_t)h * (1 + (size_t)w * 4));
	for (int y = 0; y < h; ++y)
	{
		uint8_t *row = &raw[(size_t)y * (1 + (size_t)w * 4)];
		row[0] = 0;
		std::memcpy(row + 1, rgba + (size_t)y * (size_t)w * 4, (size_t)w * 4);
	}
	uLongf zlen = compressBound((uLong)raw.size());
	std::vector<uint8_t> zbuf(zlen);
	if (compress2(zbuf.data(), &zlen, raw.data(), (uLong)raw.size(), 6) != Z_OK)
		return false;

	FILE *f = std::fopen(path, "wb");
	if (!f)
		return false;
	static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	std::fwrite(sig, 1, 8, f);
	uint8_t ihdr[13] = {
		(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
		(uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
		8, 6, 0, 0, 0
	};
	writePngChunk(f, "IHDR", ihdr, 13);
	writePngChunk(f, "IDAT", zbuf.data(), (uint32_t)zlen);
	writePngChunk(f, "IEND", nullptr, 0);
	std::fclose(f);
	return true;
}

bool loadObjMesh(const char *path, std::vector<ObjMeshVertex> &out)
{
	FILE *f = std::fopen(path, "r");
	if (!f)
		return false;

	std::vector<float> pos, nrm, uv;
	char line[512];
	out.clear();

	auto parseIdx = [](const char *tok, int &vi, int &ti, int &ni) {
		vi = ti = ni = 0;
		const char *p = tok;
		vi = std::atoi(p);
		const char *s1 = std::strchr(p, '/');
		if (s1)
		{
			if (s1[1] != '/' && s1[1] != 0)
				ti = std::atoi(s1 + 1);
			const char *s2 = std::strchr(s1 + 1, '/');
			if (s2 && s2[1] != 0)
				ni = std::atoi(s2 + 1);
		}
	};

	while (std::fgets(line, sizeof line, f))
	{
		if (line[0] == 'v' && line[1] == ' ')
		{
			float x = 0, y = 0, z = 0;
			if (std::sscanf(line + 2, "%f %f %f", &x, &y, &z) == 3)
			{
				pos.push_back(x);
				pos.push_back(y);
				pos.push_back(z);
			}
		}
		else if (line[0] == 'v' && line[1] == 't' && line[2] == ' ')
		{
			float u = 0, v = 0;
			if (std::sscanf(line + 3, "%f %f", &u, &v) >= 2)
			{
				uv.push_back(u);
				uv.push_back(1.0f - v);
			}
		}
		else if (line[0] == 'v' && line[1] == 'n' && line[2] == ' ')
		{
			float nx = 0, ny = 1, nz = 0;
			if (std::sscanf(line + 3, "%f %f %f", &nx, &ny, &nz) == 3)
			{
				nrm.push_back(nx);
				nrm.push_back(ny);
				nrm.push_back(nz);
			}
		}
		else if (line[0] == 'f' && line[1] == ' ')
		{
			char *toks[8];
			int nt = 0;
			char *p = line + 2;
			while (*p && nt < 8)
			{
				while (*p == ' ' || *p == '\t')
					++p;
				if (!*p || *p == '\r' || *p == '\n')
					break;
				toks[nt++] = p;
				while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
					++p;
				if (*p)
					*p++ = 0;
			}
			if (nt < 3)
				continue;
			ObjMeshVertex fv[8]{};
			for (int i = 0; i < nt; ++i)
			{
				int vi = 0, ti = 0, ni = 0;
				parseIdx(toks[i], vi, ti, ni);
				if (vi < 0) vi = (int)(pos.size() / 3) + 1 + vi;
				if (ti < 0) ti = (int)(uv.size() / 2) + 1 + ti;
				if (ni < 0) ni = (int)(nrm.size() / 3) + 1 + ni;
				if (vi > 0 && (size_t)vi * 3 <= pos.size())
				{
					fv[i].x = pos[(vi - 1) * 3 + 0];
					fv[i].y = pos[(vi - 1) * 3 + 1];
					fv[i].z = pos[(vi - 1) * 3 + 2];
				}
				if (ti > 0 && (size_t)ti * 2 <= uv.size())
				{
					fv[i].u = uv[(ti - 1) * 2 + 0];
					fv[i].v = uv[(ti - 1) * 2 + 1];
				}
				if (ni > 0 && (size_t)ni * 3 <= nrm.size())
				{
					fv[i].nx = nrm[(ni - 1) * 3 + 0];
					fv[i].ny = nrm[(ni - 1) * 3 + 1];
					fv[i].nz = nrm[(ni - 1) * 3 + 2];
				}
				else
				{
					fv[i].ny = 1.0f;
				}
			}
			for (int i = 1; i + 1 < nt; ++i)
			{
				out.push_back(fv[0]);
				out.push_back(fv[i]);
				out.push_back(fv[i + 1]);
			}
		}
	}
	std::fclose(f);
	return !out.empty();
}

} // namespace nxm
