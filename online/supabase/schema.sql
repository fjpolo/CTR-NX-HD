-- CTR-NX online: salas para partidas entre Switch (Supabase / PostgreSQL).
--
-- Cómo usarlo: en el panel de Supabase, SQL Editor -> pegar este archivo entero -> Run. Se puede volver a ejecutar
-- (borra y vuelve a crear las funciones; las tablas solo se crean si no existen).
--
-- Seguridad: las tablas tienen RLS activado y NINGUNA política, así que la clave pública (anon / publishable) no puede
-- leerlas ni escribirlas directamente. Todo pasa por las funciones ctr_* (SECURITY DEFINER), que comprueban la
-- identidad del jugador (id + secreto que genera la consola la primera vez y guarda en sdmc:/switch/ctr-nx/online.ini).
-- Las contraseñas de las salas se guardan cifradas con bcrypt (pgcrypto), nunca en claro.
--
-- Limpieza sin tareas programadas: cada llamada borra a los jugadores que llevan más de 20 s sin dar señales (la consola
-- pregunta el estado de la sala cada segundo), pasa el anfitrión al siguiente y borra las salas vacías.

create extension if not exists pgcrypto with schema extensions;

create table if not exists public.ctr_players (
    id          uuid primary key,
    secret_hash text not null,
    name        text not null,
    created_at  timestamptz not null default now(),
    seen_at     timestamptz not null default now()
);

create table if not exists public.ctr_rooms (
    id            uuid primary key default gen_random_uuid(),
    code          text not null unique,
    name          text not null,
    kind          text not null check (kind in ('quick', 'private')),
    password_hash text,
    host          uuid not null,
    track         smallint not null default 0 check (track between 0 and 17),
    laps          smallint not null default 3 check (laps in (1, 3, 5, 7)),
    max_players   smallint not null default 8 check (max_players between 2 and 8),
    state         text not null default 'lobby' check (state in ('lobby', 'starting', 'racing')),
    start_at      timestamptz,
    created_at    timestamptz not null default now(),
    updated_at    timestamptz not null default now()
);

create table if not exists public.ctr_room_players (
    room_id   uuid not null references public.ctr_rooms (id) on delete cascade,
    player_id uuid not null references public.ctr_players (id) on delete cascade,
    slot      smallint not null check (slot between 0 and 7),
    name      text not null,
    character smallint not null default 0 check (character between 0 and 14),
    ready     boolean not null default false,
    joined_at timestamptz not null default now(),
    last_seen timestamptz not null default now(),
    primary key (room_id, player_id),
    unique (room_id, slot)
);
create unique index if not exists ctr_room_players_one_room on public.ctr_room_players (player_id);

alter table public.ctr_players enable row level security;
alter table public.ctr_rooms enable row level security;
alter table public.ctr_room_players enable row level security;
revoke all on public.ctr_players, public.ctr_rooms, public.ctr_room_players from anon, authenticated;

-- ------------------------------------------------------------------------------------------------ ayudas internas
-- Errores: excepciones con el texto 'CTR:<código>' (la consola los traduce): auth, name, room_gone, room_full,
-- bad_password, not_lobby, not_host, taken, not_ready, few_players, bad_value, not_in_room.

create or replace function public._ctr_clean_name(p text) returns text
language sql immutable as $$
    select left(regexp_replace(coalesce(trim(p), ''), '[[:cntrl:]]', '', 'g'), 16)
$$;

create or replace function public._ctr_auth(p_player uuid, p_secret text, p_name text default null) returns void
language plpgsql security definer set search_path = public, extensions as $$
declare
    v_hash text;
    v_name text := public._ctr_clean_name(p_name);
begin
    if p_player is null or coalesce(length(p_secret), 0) < 16 then
        raise exception 'CTR:auth';
    end if;
    select secret_hash into v_hash from ctr_players where id = p_player;
    if v_hash is null then
        if v_name = '' then v_name := 'JUGADOR'; end if;
        insert into ctr_players (id, secret_hash, name) values (p_player, crypt(p_secret, gen_salt('bf', 6)), v_name);
    elsif v_hash <> crypt(p_secret, v_hash) then
        raise exception 'CTR:auth';
    else
        update ctr_players set seen_at = now(), name = case when v_name <> '' then v_name else name end
         where id = p_player;
    end if;
end $$;

create or replace function public._ctr_cleanup() returns void
language plpgsql security definer set search_path = public as $$
begin
    delete from ctr_room_players where last_seen < now() - interval '20 seconds';
    delete from ctr_rooms r where not exists (select 1 from ctr_room_players p where p.room_id = r.id);
    -- anfitrión que se fue: pasa al jugador de hueco más bajo
    update ctr_rooms r set host = (select p.player_id from ctr_room_players p where p.room_id = r.id order by p.slot limit 1),
                           updated_at = now()
     where not exists (select 1 from ctr_room_players p where p.room_id = r.id and p.player_id = r.host);
    -- una salida que se quedó a medias vuelve a la sala
    update ctr_rooms set state = 'lobby', start_at = null, updated_at = now()
     where state = 'starting' and start_at < now() - interval '60 seconds';
    -- identidades que no se usan desde hace un mes
    delete from ctr_players where seen_at < now() - interval '30 days';
end $$;

create or replace function public._ctr_new_code() returns text
language plpgsql as $$
declare
    v text;
begin
    loop
        v := upper(substr(translate(encode(extensions.gen_random_bytes(6), 'base64'), '+/=0O1I', 'XYZ'), 1, 5));
        exit when length(v) = 5 and not exists (select 1 from public.ctr_rooms where code = v);
    end loop;
    return v;
end $$;

-- Mete al jugador en la sala (hueco y personaje libres). La sala debe estar bloqueada por quien llama.
create or replace function public._ctr_enter(p_room uuid, p_player uuid) returns void
language plpgsql security definer set search_path = public as $$
declare
    v_slot smallint;
    v_char smallint;
    v_name text;
begin
    delete from ctr_room_players where player_id = p_player;
    select min(s) into v_slot from generate_series(0, 7) s
     where not exists (select 1 from ctr_room_players p where p.room_id = p_room and p.slot = s);
    select min(c) into v_char from generate_series(0, 14) c
     where not exists (select 1 from ctr_room_players p where p.room_id = p_room and p.character = c);
    select name into v_name from ctr_players where id = p_player;
    insert into ctr_room_players (room_id, player_id, slot, name, character)
    values (p_room, p_player, v_slot, v_name, coalesce(v_char, 0));
    update ctr_rooms set updated_at = now() where id = p_room;
end $$;

-- Estado completo de la sala tal y como lo ve un jugador.
create or replace function public._ctr_state(p_room uuid, p_player uuid) returns jsonb
language sql stable security definer set search_path = public as $$
    select jsonb_build_object(
        'now', extract(epoch from now()),
        'room', jsonb_build_object(
            'id', r.id, 'code', r.code, 'name', r.name, 'kind', r.kind, 'locked', r.password_hash is not null,
            'track', r.track, 'laps', r.laps, 'max', r.max_players, 'state', r.state,
            'start_in', case when r.start_at is null then -1 else greatest(0, extract(epoch from r.start_at - now())) end),
        'players', coalesce((select jsonb_agg(jsonb_build_object(
                'slot', p.slot, 'name', p.name, 'character', p.character, 'ready', p.ready,
                'host', p.player_id = r.host, 'you', p.player_id = p_player) order by p.slot)
            from ctr_room_players p where p.room_id = r.id), '[]'::jsonb))
      from ctr_rooms r where r.id = p_room
$$;

-- Salida automática de las partidas rápidas: 2 o más jugadores y todos listos.
create or replace function public._ctr_auto_start(p_room uuid) returns void
language plpgsql security definer set search_path = public as $$
begin
    update ctr_rooms r set state = 'starting', start_at = now() + interval '5 seconds', updated_at = now()
     where r.id = p_room and r.kind = 'quick' and r.state = 'lobby'
       and (select count(*) from ctr_room_players p where p.room_id = r.id) >= 2
       and not exists (select 1 from ctr_room_players p where p.room_id = r.id and not p.ready);
end $$;

create or replace function public._ctr_room_of(p_player uuid) returns uuid
language sql stable security definer set search_path = public as $$
    select room_id from ctr_room_players where player_id = p_player
$$;

-- ------------------------------------------------------------------------------------------------ API (anon)

-- Registro / comprobación del jugador. Devuelve {ok, room} (la sala donde sigue, si la hay).
create or replace function public.ctr_hello(p_player uuid, p_secret text, p_name text) returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret, p_name);
    perform _ctr_cleanup();
    return jsonb_build_object('ok', true, 'room', _ctr_room_of(p_player));
end $$;

-- Lista de salas: de partida rápida y con contraseña (las privadas salen con candado).
create or replace function public.ctr_list_rooms(p_player uuid, p_secret text) returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret);
    perform _ctr_cleanup();
    return coalesce((select jsonb_agg(x order by x->>'state', (x->>'count')::int desc) from (
        select jsonb_build_object(
            'id', r.id, 'code', r.code, 'name', r.name, 'kind', r.kind, 'locked', r.password_hash is not null,
            'track', r.track, 'laps', r.laps, 'max', r.max_players, 'state', r.state,
            'count', (select count(*) from ctr_room_players p where p.room_id = r.id),
            'host', (select p.name from ctr_room_players p where p.room_id = r.id and p.player_id = r.host)) x
          from ctr_rooms r order by r.created_at desc limit 40) s), '[]'::jsonb);
end $$;

-- Partida rápida: la sala rápida con sitio más llena; si no hay, crea una (pista al azar, 3 vueltas, 8 jugadores).
create or replace function public.ctr_quick_match(p_player uuid, p_secret text, p_name text) returns jsonb
language plpgsql security definer set search_path = public as $$
declare
    v_room uuid;
    v_code text;
begin
    perform _ctr_auth(p_player, p_secret, p_name);
    perform _ctr_cleanup();
    delete from ctr_room_players where player_id = p_player;
    select r.id into v_room from ctr_rooms r
     where r.kind = 'quick' and r.state = 'lobby'
       and (select count(*) from ctr_room_players p where p.room_id = r.id) < r.max_players
     order by (select count(*) from ctr_room_players p where p.room_id = r.id) desc, r.created_at
     limit 1 for update skip locked;
    if v_room is null then
        v_code := _ctr_new_code();
        insert into ctr_rooms (code, name, kind, host, track, laps, max_players)
        values (v_code, 'PARTIDA RAPIDA ' || v_code, 'quick', p_player, floor(random() * 18)::smallint, 3, 8)
        returning id into v_room;
    end if;
    perform _ctr_enter(v_room, p_player);
    return _ctr_state(v_room, p_player);
end $$;

-- Sala con contraseña: el anfitrión elige nombre, contraseña, pista, vueltas y límite de jugadores (2-8).
create or replace function public.ctr_create_room(p_player uuid, p_secret text, p_name text, p_room_name text,
                                                  p_password text, p_track int, p_laps int, p_max int) returns jsonb
language plpgsql security definer set search_path = public, extensions as $$
declare
    v_room uuid;
    v_code text;
    v_rname text := public._ctr_clean_name(p_room_name);
begin
    perform _ctr_auth(p_player, p_secret, p_name);
    perform _ctr_cleanup();
    if coalesce(length(p_password), 0) < 1 or length(p_password) > 32 then raise exception 'CTR:bad_password'; end if;
    if p_track not between 0 and 17 or p_laps not in (1, 3, 5, 7) or p_max not between 2 and 8 then
        raise exception 'CTR:bad_value';
    end if;
    delete from ctr_room_players where player_id = p_player;
    v_code := _ctr_new_code();
    if v_rname = '' then v_rname := 'SALA ' || v_code; end if;
    insert into ctr_rooms (code, name, kind, password_hash, host, track, laps, max_players)
    values (v_code, v_rname, 'private', crypt(p_password, gen_salt('bf', 6)), p_player, p_track, p_laps, p_max)
    returning id into v_room;
    perform _ctr_enter(v_room, p_player);
    return _ctr_state(v_room, p_player);
end $$;

create or replace function public.ctr_join_room(p_player uuid, p_secret text, p_name text, p_room uuid, p_password text)
returns jsonb
language plpgsql security definer set search_path = public, extensions as $$
declare
    r ctr_rooms;
begin
    perform _ctr_auth(p_player, p_secret, p_name);
    perform _ctr_cleanup();
    select * into r from ctr_rooms where id = p_room for update;
    if r.id is null then raise exception 'CTR:room_gone'; end if;
    if exists (select 1 from ctr_room_players where room_id = p_room and player_id = p_player) then
        return _ctr_state(p_room, p_player);
    end if;
    if r.state <> 'lobby' then raise exception 'CTR:not_lobby'; end if;
    if r.password_hash is not null and r.password_hash <> crypt(coalesce(p_password, ''), r.password_hash) then
        raise exception 'CTR:bad_password';
    end if;
    if (select count(*) from ctr_room_players where room_id = p_room) >= r.max_players then
        raise exception 'CTR:room_full';
    end if;
    perform _ctr_enter(p_room, p_player);
    return _ctr_state(p_room, p_player);
end $$;

-- Latido (cada segundo desde la consola) y estado de la sala.
create or replace function public.ctr_room_state(p_player uuid, p_secret text, p_room uuid) returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret);
    update ctr_room_players set last_seen = now() where room_id = p_room and player_id = p_player;
    if not found then raise exception 'CTR:not_in_room'; end if;
    perform _ctr_cleanup();
    perform _ctr_auto_start(p_room);
    return _ctr_state(p_room, p_player);
end $$;

-- Personaje y «listo». Un personaje solo puede llevarlo un jugador por sala.
create or replace function public.ctr_set_player(p_player uuid, p_secret text, p_room uuid, p_character int, p_ready boolean)
returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret);
    if p_character not between 0 and 14 then raise exception 'CTR:bad_value'; end if;
    perform 1 from ctr_rooms where id = p_room and state = 'lobby' for update;
    if not found then raise exception 'CTR:not_lobby'; end if;
    if exists (select 1 from ctr_room_players where room_id = p_room and player_id <> p_player and character = p_character) then
        raise exception 'CTR:taken';
    end if;
    update ctr_room_players set character = p_character, ready = p_ready, last_seen = now()
     where room_id = p_room and player_id = p_player;
    if not found then raise exception 'CTR:not_in_room'; end if;
    perform _ctr_auto_start(p_room);
    return _ctr_state(p_room, p_player);
end $$;

-- Ajustes del anfitrión (solo salas con contraseña): pista, vueltas y límite de jugadores. Quita el «listo» a todos.
create or replace function public.ctr_host_settings(p_player uuid, p_secret text, p_room uuid, p_track int, p_laps int, p_max int)
returns jsonb
language plpgsql security definer set search_path = public as $$
declare
    r ctr_rooms;
begin
    perform _ctr_auth(p_player, p_secret);
    select * into r from ctr_rooms where id = p_room for update;
    if r.id is null then raise exception 'CTR:room_gone'; end if;
    if r.host <> p_player or r.kind <> 'private' then raise exception 'CTR:not_host'; end if;
    if r.state <> 'lobby' then raise exception 'CTR:not_lobby'; end if;
    if p_track not between 0 and 17 or p_laps not in (1, 3, 5, 7) or p_max not between 2 and 8 then
        raise exception 'CTR:bad_value';
    end if;
    if p_max < (select count(*) from ctr_room_players where room_id = p_room) then raise exception 'CTR:room_full'; end if;
    update ctr_rooms set track = p_track, laps = p_laps, max_players = p_max, updated_at = now() where id = p_room;
    update ctr_room_players set ready = false where room_id = p_room;
    return _ctr_state(p_room, p_player);
end $$;

-- Salida (anfitrión de sala con contraseña): 2 o más jugadores y todos listos; cuenta atrás de 5 s.
create or replace function public.ctr_start(p_player uuid, p_secret text, p_room uuid) returns jsonb
language plpgsql security definer set search_path = public as $$
declare
    r ctr_rooms;
begin
    perform _ctr_auth(p_player, p_secret);
    select * into r from ctr_rooms where id = p_room for update;
    if r.id is null then raise exception 'CTR:room_gone'; end if;
    if r.host <> p_player then raise exception 'CTR:not_host'; end if;
    if r.state <> 'lobby' then raise exception 'CTR:not_lobby'; end if;
    if (select count(*) from ctr_room_players where room_id = p_room) < 2 then raise exception 'CTR:few_players'; end if;
    if exists (select 1 from ctr_room_players where room_id = p_room and not ready) then raise exception 'CTR:not_ready'; end if;
    update ctr_rooms set state = 'starting', start_at = now() + interval '5 seconds', updated_at = now() where id = p_room;
    return _ctr_state(p_room, p_player);
end $$;

-- Cancelar la salida (anfitrión): la sala vuelve a la espera y nadie queda listo.
create or replace function public.ctr_cancel_start(p_player uuid, p_secret text, p_room uuid) returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret);
    update ctr_rooms set state = 'lobby', start_at = null, updated_at = now() where id = p_room and host = p_player;
    if not found then raise exception 'CTR:not_host'; end if;
    update ctr_room_players set ready = false where room_id = p_room;
    return _ctr_state(p_room, p_player);
end $$;

create or replace function public.ctr_leave(p_player uuid, p_secret text) returns jsonb
language plpgsql security definer set search_path = public as $$
begin
    perform _ctr_auth(p_player, p_secret);
    delete from ctr_room_players where player_id = p_player;
    perform _ctr_cleanup();
    return jsonb_build_object('ok', true);
end $$;

-- Solo las funciones públicas se pueden llamar con la clave pública.
revoke execute on all functions in schema public from public, anon, authenticated;
grant execute on function public.ctr_hello(uuid, text, text),
                          public.ctr_list_rooms(uuid, text),
                          public.ctr_quick_match(uuid, text, text),
                          public.ctr_create_room(uuid, text, text, text, text, int, int, int),
                          public.ctr_join_room(uuid, text, text, uuid, text),
                          public.ctr_room_state(uuid, text, uuid),
                          public.ctr_set_player(uuid, text, uuid, int, boolean),
                          public.ctr_host_settings(uuid, text, uuid, int, int, int),
                          public.ctr_start(uuid, text, uuid),
                          public.ctr_cancel_start(uuid, text, uuid),
                          public.ctr_leave(uuid, text)
   to anon, authenticated;
