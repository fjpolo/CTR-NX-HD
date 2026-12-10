# CTR-NX — Crash Team Racing para Nintendo Switch

Port nativo (homebrew, NRO) de **Crash Team Racing** (PS1, NTSC-U, SCUS-94426) para Nintendo Switch, basado en la
descompilación [ctr-native](https://github.com/CTR-tools/ctr-native) (CTR-ModSDK). Gráficos con deko3d, 60 FPS.

> **Este port es GRATUITO. Si has pagado por él, te han estafado.**
> This port is FREE. If you paid for it, you have been scammed.
> Este port é GRATUITO. Se você pagou por ele, foi enganado.

**No incluye ningún dato del juego.** Necesitas tu propia copia del disco de PS1 (NTSC-U) volcada como imagen BIN de una
sola pista (MODE2/2352).

## Instalación

1. Descarga [CTR-NX-1.0.zip](https://gitlab.com/api/v4/projects/alexyt2021es%2FCTR-NX/packages/generic/ctr-nx/1.0/CTR-NX-1.0.zip) y extrae su contenido en la raíz de la SD. El NRO quedará en `sdmc:/switch/ctr-nx/ctr-nx.nro`.
2. Copia tu propia copia original del disco PS1 NTSC-U, como BIN de una pista MODE2/2352, a `sdmc:/switch/ctr-nx/assets/ctr-u.bin`.
3. Abre el menú de homebrew **con un juego en modo aplicación** (mantén R al abrir un juego) y lanza *Crash Team Racing*.

El ZIP no incluye la ISO/BIN ni datos del juego; solo instala el NRO y deja una nota en la carpeta donde debe ir tu copia.
## Funciones

- 60 FPS (o 30, a elegir en el menú) a la velocidad original del juego.
- Menú del port con **−** y **+** a la vez: resolución interna, filtros, formato 4:3 / 16:9, FPS, volumen.
- Actualizador automático: al abrir, busca una versión nueva en este proyecto y la instala si aceptas (solo el NRO;
  tu disco y tus partidas no se tocan).

## English

Download [CTR-NX-1.0.zip](https://gitlab.com/api/v4/projects/alexyt2021es%2FCTR-NX/packages/generic/ctr-nx/1.0/CTR-NX-1.0.zip) and extract it at the SD card root. Place your own original NTSC-U PS1 disc dump (single-track BIN, MODE2/2352) at `sdmc:/switch/ctr-nx/assets/ctr-u.bin`. The ZIP contains no game data. Launch it from the homebrew menu in application mode (hold R on a game). Port menu: press **−** and **+** together.
## Licencia

GPL-3.0 (como ctr-native). Crash Team Racing y sus personajes son marcas de sus respectivos propietarios; este
proyecto no está afiliado a ellos.

Autor: Unknown
