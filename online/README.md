# CTR-NX online (salas entre Switch con Supabase)

## Proyecto actual

«CTR-NX Online» en la organización Crash Team Racing, `https://aqdhrmuhvgkhxxtyqxvj.supabase.co`, región us-east-1
(North Virginia). Esquema cargado el 2026-12-13. La URL y la clave publishable van compiladas en el NRO.

## Poner el servidor en marcha (si hay que rehacerlo)

1. Crea un proyecto en https://supabase.com (el plan gratis vale de sobra para las salas).
2. En el panel: **SQL Editor** → pega `supabase/schema.sql` entero → **Run**. Se puede volver a ejecutar.
3. **Project Settings → API**: copia la **Project URL** (`https://<id>.supabase.co`) y la clave **pública**
   (`anon` o `sb_publishable_...`). **Nunca** la `service_role` / secreta: esa no va en la consola.
4. En la SD, `switch/ctr-nx/online.ini` (la consola lo crea la primera vez que se abre ONLINE):
   ```
   url=https://<id>.supabase.co
   key=<clave pública>
   ```
   Deja `id`, `secret` y `nombre` como estén (son la identidad del jugador; `nombre` también se cambia con Y).
   Alternativa: compilar con `CMAKE_EXTRA="-DCTR_NX_SUPABASE_URL=... -DCTR_NX_SUPABASE_KEY=..."` para que venga de serie.

## Cómo funciona

- Las tablas (`ctr_players`, `ctr_rooms`, `ctr_room_players`) tienen RLS sin políticas: la clave pública solo puede
  llamar a las funciones `ctr_*`, que comprueban id + secreto del jugador. Contraseñas de sala con bcrypt.
- La consola llama a `/rest/v1/rpc/ctr_*` por HTTPS (libcurl, conexión reutilizada) desde un hilo en el núcleo 2.
  En una sala pregunta el estado cada segundo (latido); quien no da señales en 20 s sale de la sala, el anfitrión pasa
  al siguiente y las salas vacías se borran solas.
- **Partida rápida**: la sala rápida con sitio más llena o una nueva (pista al azar, 3 vueltas, 8 plazas). Sale sola
  (cuenta atrás de 5 s) cuando hay 2 o más jugadores y todos están LISTOS.
- **Salas con contraseña**: el anfitrión elige nombre, contraseña, pista, vueltas (1/3/5/7) y plazas (2-8); con X las
  cambia dentro de la sala y con + da la salida (2 o más, todos listos).
- Un personaje solo puede llevarlo un jugador por sala.

## Falta

La carrera en sí: Supabase no sirve para mandar posiciones 20-30 veces por segundo (va por TCP y el cupo de mensajes
del plan gratis se gasta en minutos). Siguiente fase: servidor de carrera UDP propio (protocolo de OnlineCTR, ENet)
y la parte del juego que coloca a los otros corredores.
