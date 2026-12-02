-- KupiTEG: tambah data baterai (jalankan sekali di SQL Editor)
alter table public.readings add column if not exists bat_v real;
alter table public.readings add column if not exists bat_pct int;

create or replace function public.ingest_app(p_device text, p_pin text, p_rows jsonb)
returns int language plpgsql security definer set search_path = public as $$
declare n int; terakhir jsonb;
begin
  if not public.check_pin(p_device, p_pin) then raise exception 'PIN salah'; end if;
  insert into public.readings(device_id, ts, biji, biji_status, dingin, ntc, teg_v, teg_ma, teg_mw, kipas, kipas_auto, uptime, bat_v, bat_pct)
  select p_device, coalesce((r->>'ts')::timestamptz, now()), (r->>'biji')::real, r->>'biji_status', (r->>'dingin')::real, (r->>'ntc')::real,
         (r->>'teg_v')::real, (r->>'teg_ma')::real, (r->>'teg_mw')::real, (r->>'kipas')::int, (r->>'kipas_auto')::boolean, (r->>'uptime')::int,
         (r->>'bat_v')::real, (r->>'bat_pct')::int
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
select 'ok' as hasil;
