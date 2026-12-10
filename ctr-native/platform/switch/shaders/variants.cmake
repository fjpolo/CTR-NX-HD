# Una variante de psx_fsh.glsl (uam no tiene -D): SRC, OUT, BITS.
file(READ "${SRC}" body)
file(WRITE "${OUT}" "#version 460\n#define BITS ${BITS}\n${body}")
