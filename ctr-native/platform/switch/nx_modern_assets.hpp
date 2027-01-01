#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace nxm
{

struct ObjMeshVertex
{
	float x, y, z;
	float nx, ny, nz;
	float u, v;
};

void ensureDir(const char *path);
void ensureModernDirs();
uint64_t makeTexKey(uint16_t tpage, uint16_t clut, uint8_t umin, uint8_t vmin, uint8_t umax, uint8_t vmax);
void formatTexName(char *out, size_t n, uint16_t tpage, uint16_t clut, uint8_t umin, uint8_t vmin, uint8_t umax, uint8_t vmax);
bool loadRgbaImage(const char *path, int &w, int &h, std::vector<uint8_t> &rgba);
bool writeRgbaPng(const char *path, int w, int h, const uint8_t *rgba);
bool loadObjMesh(const char *path, std::vector<ObjMeshVertex> &out);

} // namespace nxm
