-- ============================================================
--  KupiTEG online - skema database Supabase
--  Jalankan sekali di Supabase: SQL Editor -> New query -> tempel -> Run
-- ============================================================

-- 1) Status alat (satu baris per ESP32). secret & app_pin TIDAK bisa dibaca publik.
create table if not exists public.device_state (
  device_id   text primary key,
  secret      text not null,               -- kunci rahasia ESP32 (sama dengan DEVICE_SECRET di cloud_config.h)
  app_pin     text not null,               -- PIN aplikasi untuk mengatur kipas & batch
  name        text not null default 'KupiTEG-01',
  last_seen   timestamptz,
  last        jsonb,                       -- bacaan sensor terakhir
  fan_pct     int not null default 100,    -- perintah kipas dari aplikasi
  fan_auto    boolean not null default false,
  fan_seq     int not null default 0       -- naik 1 setiap ada perintah kipas baru
);

-- 2) Riwayat bacaan sensor (ESP32 mengirim tiap ~2 detik)
create table if not exists public.readings (
  id          bigint generated always as identity primary key,
  device_id   text not null,
  ts          timestamptz not null default now(),
  biji        real,  biji_status text,
  dingin      real,  ntc real,
  teg_v       real,  teg_ma real, teg_mw real,
  kipas       int,   kipas_auto boolean,
  uptime      int
);
create index if not exists readings_dev_ts on public.readings (device_id, ts desc);

-- 3) Batch roasting
create table if not exists public.batches (
  id          bigint generated always as identity primary key,
  device_id   text not null,
  no          int not null,
  bean        text not null default 'Tanpa nama',
  weight_g    int,
  start_at    timestamptz not null default now(),
  end_at      timestamptz,                 -- null = sedang roasting
  events      jsonb not null default '{"charge":0}'::jsonb,  -- detik sejak mulai
  note        text not null default '',
  drop_t real, tp_t real, c1_t real, dev_pct int, energy_mwh real, dt_avg real
);
create index if not exists batches_dev_start on public.batches (device_id, start_at desc);

-- ---------- keamanan: publik hanya boleh MEMBACA readings & batches ----------
alter table public.device_state enable row level security;
alter table public.readings     enable row level security;
alter table public.batches      enable row level security;
drop policy if exists "baca readings" on public.readings;
create policy "baca readings" on public.readings for select to anon, authenticated using (true);
drop policy if exists "baca batches" on public.batches;
create policy "baca batches" on public.batches for select to anon, authenticated using (true);
-- device_state tidak punya policy -> tidak bisa dibaca/ditulis langsung (hanya lewat fungsi di bawah)

-- ---------- fungsi untuk ESP32 ----------
create or replace function public.ingest(p_device text, p_secret text, p_data jsonb)
returns jsonb language plpgsql security definer set search_path = public as $$
declare d public.device_state;
begin
  select * into d from public.device_state where device_id = p_device;
  if d is null or d.secret <> p_secret then raise exception 'device/secret salah'; end if;
  insert into public.readings(device_id, biji, biji_status, dingin, ntc, teg_v, teg_ma, teg_mw, kipas, kipas_auto, uptime)
  values (p_device, (p_data->>'biji')::real, p_data->>'biji_status', (p_data->>'dingin')::real, (p_data->>'ntc')::real,
          (p_data->>'teg_v')::real, (p_data->>'teg_ma')::real, (p_data->>'teg_mw')::real,
          (p_data->>'kipas')::int, (p_data->>'kipas_auto')::boolean, (p_data->>'uptime')::int);
  update public.device_state set last = p_data, last_seen = now() where device_id = p_device;
  -- bersih-bersih: hapus bacaan lebih dari 60 hari (sesekali saja)
  if random() < 0.002 then delete from public.readings where device_id = p_device and ts < now() - interval '60 days'; end if;
  return jsonb_build_object('fan_pct', d.fan_pct, 'fan_auto', d.fan_auto, 'fan_seq', d.fan_seq);
end $$;

-- ---------- fungsi untuk aplikasi web ----------
create or replace function public.get_device(p_device text)
returns jsonb language sql security definer set search_path = public as $$
  select jsonb_build_object('device_id', device_id, 'name', name, 'last', last, 'last_seen', last_seen,
         'age_s', extract(epoch from now() - last_seen), 'fan_pct', fan_pct, 'fan_auto', fan_auto)
  from public.device_state where device_id = p_device;
$$;

create or replace function public.check_pin(p_device text, p_pin text)
returns boolean language sql security definer set search_path = public as $$
  select exists(select 1 from public.device_state where device_id = p_device and app_pin = p_pin);
$$;

create or replace function public.set_fan(p_device text, p_pin text, p_pct int, p_auto boolean)
returns jsonb language plpgsql security definer set search_path = public as $$
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  update public.device_state set fan_pct = greatest(0, least(100, p_pct)), fan_auto = p_auto, fan_seq = fan_seq + 1
  where device_id = p_device;
  return public.get_device(p_device);
end $$;

create or replace function public.set_name(p_device text, p_pin text, p_name text)
returns void language plpgsql security definer set search_path = public as $$
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  update public.device_state set name = left(p_name, 40) where device_id = p_device;
end $$;

create or replace function public.start_batch(p_device text, p_pin text, p_bean text, p_weight int)
returns public.batches language plpgsql security definer set search_path = public as $$
declare b public.batches;
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  if exists(select 1 from public.batches where device_id = p_device and end_at is null) then
    raise exception 'Masih ada batch yang sedang berjalan'; end if;
  insert into public.batches(device_id, no, bean, weight_g)
  values (p_device, coalesce((select max(no) from public.batches where device_id = p_device), 0) + 1,
          coalesce(nullif(trim(p_bean), ''), 'Tanpa nama'), p_weight)
  returning * into b;
  return b;
end $$;

create or replace function public.update_batch(p_device text, p_pin text, p_id bigint, p_events jsonb, p_note text)
returns void language plpgsql security definer set search_path = public as $$
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  update public.batches set events = coalesce(p_events, events), note = coalesce(p_note, note)
  where id = p_id and device_id = p_device;
end $$;

create or replace function public.finish_batch(p_device text, p_pin text, p_id bigint, p_events jsonb, p_stats jsonb)
returns void language plpgsql security definer set search_path = public as $$
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  update public.batches set end_at = now(), events = p_events,
    drop_t = (p_stats->>'drop_t')::real, tp_t = (p_stats->>'tp_t')::real, c1_t = (p_stats->>'c1_t')::real,
    dev_pct = (p_stats->>'dev_pct')::int, energy_mwh = (p_stats->>'energy_mwh')::real, dt_avg = (p_stats->>'dt_avg')::real
  where id = p_id and device_id = p_device;
end $$;

create or replace function public.delete_batch(p_device text, p_pin text, p_id bigint)
returns void language plpgsql security definer set search_path = public as $$
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  delete from public.batches where id = p_id and device_id = p_device;
end $$;

-- energi TEG (mWh) sejak waktu tertentu, dihitung dari daya x selang waktu
create or replace function public.energy_since(p_device text, p_from timestamptz)
returns real language sql security definer set search_path = public as $$
  select coalesce(sum(greatest(teg_mw, 0) * least(dt, 10)) / 3600.0, 0)::real from (
    select teg_mw, extract(epoch from ts - lag(ts) over (order by ts)) as dt
    from public.readings where device_id = p_device and ts >= p_from
  ) x where dt is not null;
$$;

revoke all on function public.ingest(text, text, jsonb) from public;
grant execute on function public.ingest(text, text, jsonb) to anon, authenticated;
grant execute on function public.get_device(text), public.check_pin(text, text), public.set_fan(text, text, int, boolean),
  public.set_name(text, text, text), public.start_batch(text, text, text, int), public.update_batch(text, text, bigint, jsonb, text),
  public.finish_batch(text, text, bigint, jsonb, jsonb), public.delete_batch(text, text, bigint), public.energy_since(text, timestamptz)
  to anon, authenticated;


-- ---------- fungsi untuk aplikasi (jalur BLE: HP yang mengirim data ke cloud) ----------
-- p_rows = array JSON: [{"ts":"2026-11-27T12:00:00Z","biji":..,"biji_status":"ok",...}, ...]
create or replace function public.ingest_app(p_device text, p_pin text, p_rows jsonb)
returns int language plpgsql security definer set search_path = public as $$
declare n int; terakhir jsonb;
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  insert into public.readings(device_id, ts, biji, biji_status, dingin, ntc, teg_v, teg_ma, teg_mw, kipas, kipas_auto, uptime)
  select p_device, coalesce((r->>'ts')::timestamptz, now()), (r->>'biji')::real, r->>'biji_status', (r->>'dingin')::real, (r->>'ntc')::real,
         (r->>'teg_v')::real, (r->>'teg_ma')::real, (r->>'teg_mw')::real, (r->>'kipas')::int, (r->>'kipas_auto')::boolean, (r->>'uptime')::int
  from jsonb_array_elements(p_rows) r;
  get diagnostics n = row_count;
  select r into terakhir from jsonb_array_elements(p_rows) r order by (r->>'ts') desc limit 1;
  if terakhir is not null then
    update public.device_state set last = terakhir, last_seen = greatest(coalesce(last_seen, '-infinity'), (terakhir->>'ts')::timestamptz)
    where device_id = p_device;
  end if;
  if random() < 0.01 then delete from public.readings where device_id = p_device and ts < now() - interval '60 days'; end if;
  return n;
end $$;
grant execute on function public.ingest_app(text, text, jsonb) to anon, authenticated;

-- izin dasar Data API (project ini tidak memberi akses otomatis ke tabel baru)
grant usage on schema public to anon, authenticated;
grant select on public.readings, public.batches to anon, authenticated;

-- ---------- data awal: alat kamu ----------
-- GANTI dua nilai di bawah sebelum Run (atau biarkan Claude mengisinya):
insert into public.device_state(device_id, secret, app_pin, name)
values ('kupiteg-01', 'GANTI_SECRET_ESP32', 'GANTI_PIN', 'KupiTEG-01')
on conflict (device_id) do nothing;
