# Telemetry receiver (reference)

A small server for the bridge's store-and-forward telemetry. The Pi queues finished trips (with their GPS track) and charge sessions in a SQLite file and
`scripts/aa-bridge-upload.py` posts them here when its USB Wi-Fi adapter joins an allowlisted network. Standard library Python only.

```
AA_RECEIVER_TOKEN=$(openssl rand -hex 24) ./receiver.py --data /srv/aa-bridge --port 8099
```
It listens on 127.0.0.1 and speaks plain HTTP: put your web server's TLS in front of it. The bridge refuses non-https URLs and never turns certificate
checking off. Example nginx location:

```
location /aa-bridge/ { proxy_pass http://127.0.0.1:8099/; client_max_body_size 8m; }
```
then `url=https://your.host/aa-bridge` in the Pi's `/etc/aa-bridge/telemetry.conf` (see `systemd/telemetry.conf.example`).

## Protocol v1

`POST <url>/v1/ingest`, `Content-Type: application/json`, `Authorization: Bearer <token>`, `Idempotency-Key: <the document's id>`, body = one JSON document.

| Answer | Meaning | Bridge does |
|---|---|---|
| 200 | stored | deletes its copy |
| 409 | that id is already stored | deletes its copy |
| 400, 422 | the document itself is the problem | marks it rejected (`up=2`, never retried) and carries on |
| anything else (401, 403, 404, 413, 429, 5xx, redirects, no answer) | the setup or the server has a problem, not the data | keeps everything and stops; the next timer run retries (a wrong URL or token never strands data) |

Every document has `v` (1), `id` (unique, the idempotency key), `kind` (`trip` | `charge`), `device`, `boot_id`, and SI units.
Unknown values are `null`, never invented. The Pi has no clock battery, so `wall_start`/`wall_end` are `null` until its clock was believable; `wall_est: true`
marks a start derived from the end. `truncated: true` means power was cut while the record was open; `sign_suspect: true` means the energy numbers look backwards
(the sign convention of the pack current is not yet verified on a real truck). A `trip` carries its GPS track as `data.track` (`columns` = `t_s, lat, lon, alt_m, kph, heading` and `points`, about one every 2 s) unless the Pi has
`include_track=0`. A `charge` carries its charge curve as `data.curve` (`columns` = `t_s, kw, soc, kwh, est`: seconds since the start, average power into the pack over the interval before the point, battery %, energy into the pack so far, 1 = estimated over a stretch the truck was quiet; about one point every 30 s, sent whatever `include_track` says: it has no location). A stretch with no points means the truck did not answer (it stops about 15 minutes after it is locked). A `trip` carries its profile in `data.curve` too, one point about every 10 s: `t_s, kw, soc, kwh, est, kph, alt_m, t_ext_c, heater_kw` (`kw` + = drawn from the battery, - = regen, averaged over the interval before the point; `kwh` = net used so far; `kph` the average speed over the interval; `alt_m` the GPS altitude, left out with `include_track=0`; `t_ext_c` outside; `heater_kw` the coolant heater's average power; `heat_f` / `cool_f` the share of the interval, 0..1, that the battery's thermal mode was HEAT / a cooling mode; `t_pack_c` the pack temperature, in charge curves too). A column with no value in the whole record is left out, and a null is a value that was not read. A trip's `precond_s` is the time the battery's thermal mode was heating or cooling it while driving, and `heat_s` / `cool_s` (trips and charges) split that into heating and cooling. A `charge` with `session` = 1 is not a charge but plugged-in conditioning: the truck drew power from the station without charging (keeping a cold battery warm, or warming the battery and cabin for a departure time); its `kwh_wall` is what the station supplied, `kwh_pack` is near zero, and it ends as `unplugged`, `charging` (a charge began), `done` (5 min without drawing) or `asleep`. A `charge` has `lat` / `lon`, where it happened (the first position read during it), only with `include_track=1`. A charge now also ends as `complete` once the battery reached its target and charging stopped for a minute; `kwh_heater` (trips and charges) is the energy the coolant heater drew. A `trip` with `session` = 1 is not a drive but the truck on and parked, never driven (a remote start or a warm-up with no drive after it, or the truck left on): the 12 V was over 13.5 V (the DC/DC running), with no charge or conditioning open. Its `kwh_out` is what it drew, `distance_km` is 0, and it ends as `off` (the 12 V fell below 13.5 V for 30 s), `asleep`, `plugged` or `power-off`; one under 2 minutes is not kept, and it is never merged into a neighbour or counted in Trip A / B. When the truck moves instead, that time becomes the drive's warm-up: `kwh_warmup` (net kWh drawn, parked, just before the drive), `warmup_s`, `warmup_heater_kwh` and `warmup_cool_kwh` (the coolant heater's and the A/C's share; null when not read). A drive's `kwh_out` and efficiency leave the warm-up out. Files are stored as `<data>/<kind>/<id>.json`.

### Screenshots

`POST <url>/v1/screenshot`, `Content-Type: image/png`, `Authorization: Bearer <token>`, `X-Name: shot-YYYYMMDD-HHMMSS.png` (a `-2` before `.png` for a second one
in the same second), body = the PNG. The receiver stores it as `<data>/screenshot/<name>`: 200 stored, 409 that name is already stored, 400 a bad name or not a PNG,
413 over 32 MB, 415 not `image/png`. These are the pictures from the camera button on the bridge's menu: the frame sent to the truck's screen, with the bridge's own
panels on it, taken in the Pi's local time. The uploader sends them after the records, under the same rules (allowed Wi-Fi only, not during a phone session), and
then moves each one into `uploaded/` on the Pi (the newest 50 stay there). `screenshots=0` in telemetry.conf keeps them on the Pi.

### The 12 V history

The bridge stores the 12 V battery in trips.db (table `lv`), whether or not telemetry is on: a reading every 5 minutes while the Pi is up, and at once when
the voltage moves 0.3 V (the truck switched on or off, a charge starting or ending). While the truck answers it is the truck's own reading (402A: volts; 402B:
amps, + = charging; 4028: the 12 V battery's charge %); while it is silent (asleep, or locked during a charge or a remote start) it is the OBD adapter's
reading at the port (ATRV, volts only), once a minute. 13.5 V or more means the truck is on, its DC/DC charging the battery. A reading taken before the Pi's
clock was set gets its time from the boot's clock anchor. The newest 150,000 rows are kept.

The uploader sends them after the records as documents of kind `lv`: `id` = `lv-<first wall_s>-<first row>-<last row>`, `wall_start`, `wall_end`, `columns` =
`wall_s, v, a, soc, src` (`src` 0 = the truck's reading, 1 = the adapter's; null = not read) and `points`, up to 2000 readings each. An older receiver
answers 400 for the kind: the readings stay queued on the Pi until it takes them. The dashboard's **12 V** page (`?lv`) draws them over the last 24 h, 7, 30 or
90 days, or all: the voltage (colored by where the reading came from), the current and the charge on one time axis, with the readings in a table below.

The receiver never logs request bodies or the Authorization header (locations and the token stay out of its log).

## Dashboard

`dashboard.py` shows what the receiver stored, on one page (`dashboard.html`). At the top: the totals, efficiency per trip and consumption against
outside temperature. Below, by month: every trip, and every charge that is not part of one. Standard library only, and read-only.

    python dashboard.py --data /srv/aa-bridge      # then open http://127.0.0.1:8098/

### Trips

A trip leaves home and comes back: one or more legs (the bridge's drives) and the charges on the way, AC or DC. Home is Home 1 (the first `home=` in
the Pi's config). With two homes, **Trips from** at the top picks the other; the dashboard saves it in `journeys.json` as `"base_home"`, which is left
out while it is Home 1. A charge at another home is part of the trip, and the truck counts as away until it
is back at Home 1, so a weekend at Home 2 (the drive there, the drives and charges there, the drive back) is one trip. A trip still away when the records
end is marked *not back home yet*. `journeys.py` works this out from the
records each time; nothing is stored (tests in `tests/journeys_test.py`). A trip ends:

- at a charge at home (a home in the Pi's `place=` lines). That charge is listed on its own, not as part of the trip;
- at a drive whose GPS track ends at home: within 300 m of where the truck charged at home (or of where the drive before such a charge ended). This needs `include_track=1`;
- where it is not known where the truck stopped: at a stop of more than 2 hours. A stop with a charge away from home, or after a track that ended away, does not end it.
  Neither does the stop after a move of under 1 mi from such a stop: charging at work, moving to another spot, working on, then driving home is one trip.

Parked with the truck on (`session` = 1 trips) joins the trip open at the time, as a stop between its legs; with none open it is listed on its own. A trip's efficiency stays moving only; the **Truck on, parked** tile adds the legs' warm-ups and the parked records, with the efficiency counting them, and a leg shows its warm-up and its efficiency with it.

Plugged-in conditioning, the charge log's sessions, and charges not on a trip are listed on their own; click one to open it in place. A trip with 150 mi of
driving, or 50 mi with a DC fast charge, is marked *long trip*. Costs are what is known: `journeys.json`, the charge log, or the sample. Otherwise a charge is
priced at the rate box of its place (Home, Home 2 ..., Work, Away). To price one charge, open it and click **Set price** on its Cost line: a total, or a
price per kWh times the kWh the station billed. A station bills by its own meter. On AC the truck measures that too (at the charger's input), so the
billed kWh may be left empty. On DC the truck only knows what went into the pack, which is less than the station delivered (charging losses, and heating
or cooling the battery), so a DC price needs the kWh billed from the receipt or the station's app; the charge then shows what share reached the pack. A
DC charge without it is priced at the truck's estimate of what the station sent, marked "≈" (about): the energy into the pack plus the coolant heater,
the A/C compressor and the 12 V converter (its output ÷ 0.92), all of which the station feeds on DC. The charge's panel shows the pieces, and the most
the station could have sent (pack volts × the amps the truck asked for). The compressor's energy (`kwh_cool`) is itself an estimate: the bridge reads
its current (7C7 `99AB`) and converts it with a curve fitted against the pack's current on 2026-12-27. Records from before it was read are low when
the battery was chilled. Charges recorded before the bridge read these (no `kwh_dcdc`) are priced at the pack's kWh and marked "≥" (at least). The billed kWh alone may be entered too: the rate box then prices it. The
dashboard saves these in `journeys.json` under `charges` (`"cost"`, or `"price_kwh"` and `"kwh_billed"`) and keeps the previous file as
`journeys.json.bak`; **Clear** goes back to the rate box. If `journeys.json` does not parse
(say, half edited by hand), nothing is saved and the page says so.

Click a trip to open its page (`?trip=<id>`). It shows the totals; each leg with its mi/kWh along the drive (distance over energy across 2-minute
stretches), average speed, battery, the coolant heater's share, regen and outside temperature; the charge stops between the legs; a compare chart over
the whole trip; the route (the GPS track drawn without map tiles, so nothing about it is sent anywhere); the battery % and pack temperature over the
whole trip with the charging shaded; and the fast charges' power by battery %.

Click a leg to open it. It shows:
- power (drawn and regen), speed, elevation, the coolant heater and the A/C compressor (one kW scale; the compressor estimated from its current) with the battery's HEAT / cooling time shaded, battery %, and pack and outside temperature, over the drive on one time axis;
- its readings: times, moving and total time, average and top speed, climb and descent, efficiency, energy drawn, regen and the heater's share, how long the battery heated or cooled, battery %, the truck's range estimate, temperatures and cell voltages;
- the checks: the bridge's distance against the odometer, and its net kWh against the drop in the truck's energy-remaining reading. That second check reads n/a when the pack warmed or cooled 14 °F or more;
- a data-quality line, and its own compare chart.

Click a charge stop (or its card under the fast-charge chart) to open it. It shows:
- power into the pack, battery % and pack temperature over the session on one time axis, with the coolant heater and the A/C compressor (one kW
  scale, when either ran; the compressor's power is estimated from its current) and the 12 V battery's voltage, and its power by battery % (DC);
- its readings: times, energy into the pack and from the station (AC), range added at the trip's efficiency, average and peak power, where the power began to taper (DC), the station's amps and volts (AC), temperatures, the station's address, place and cost;
- the truck's energy counter, cell voltages, and a compare chart.

The page's address then names the open leg or stop (`&leg=<id>`, `&charge=<id>`), so a link opens it. One is open at a time. The old `/journeys` address
now redirects to the main page.

**Compare.** Each compare chart has two modes:
- **Over distance / Over time:** pick up to four readings and they are drawn on one plot. Each line is scaled to its own range, which is shown on its button, so the shapes line up. There is no second axis; hover for the values.
- **Against each other:** plot one reading across and one up. Each dot is a reading, and a line shows the average at each step across.

Drive readings: power, speed, efficiency (mi/kWh over 2 minutes), elevation, outside temperature, coolant heater, A/C compressor, battery %, energy remaining, energy used
and pack temperature. Energy remaining is estimated: the truck's reading at the start of each leg, less what the bridge measured used since. The buttons
set common pairs: speed vs efficiency, efficiency and elevation, efficiency and outside temperature, battery % vs energy remaining, power and speed, and
pack temperature and heater.

Charge readings: power, battery %, energy added, pack temperature, coolant heater, A/C compressor (estimated), the charge inlet's pin temperature (the warmer DC pin on DC, the AC
coupler on AC), the power the pack allows (48FB) and the 12 V battery's voltage. The buttons: charge speed vs battery %, charge speed vs pin temperature, power with the pack's
limit and pin temperature, charge speed vs pack temperature, power with battery % and pack temperature, energy added vs battery %, pack temperature with the heater and the A/C (or with the heater alone, on
a charge recorded before the bridge kept the compressor's power), and power with the 12 V battery. A derate at the
inlet shows as power falling while the pack still allows more and the pins are hot; a taper follows the pack's limit down. Only charges recorded by a
bridge from 2026-12-27 on have the pin and limit readings, from 2026-12-28 on the compressor's power at each point (`ac_kw` in the curve), and
from 2026-12-30 on the 12 V battery's voltage at each point (`lv_v`).

The choice is kept in this browser, separately for drives and for charges.

Map background: by default the route is drawn on its own, and nothing is downloaded. Start the dashboard with `--map osm` to draw it over OpenStreetMap
(or `--map https://.../{z}/{x}/{y}.png` for another tile server). The browser then downloads the map pictures for the area shown, so that server sees
roughly where the trip went; the track itself is not sent. Mind the server's usage policy (OpenStreetMap's is fine for a personal dashboard, with the credit
shown on the map).

Town names need a GeoNames city list, looked up locally: download `cities15000.zip` from https://download.geonames.org/export/dump/, unzip it, and start
the dashboard with `--places cities15000.txt`. Without it the legs are numbered, and a trip is named after its charge stops or its distance.

Corrections and what the truck cannot know go in `<data>/journeys.json` (all optional; keys are record ids):

```json
{"names":   {"<first record id>": "Christmas trip"},
 "split_before": ["<id>"], "join_before": ["<id>"], "exclude": ["<id>"], "base_home": 1,
 "charges":  {"<charge id>": {"network": "IONNA", "name": "South Hill, VA", "cost": 30.65}, "<charge id>": {"price_kwh": 0.48, "kwh_billed": 61.2}},
 "stations": [{"network": "EVgo", "name": "Graham, NC", "lat": 36.07, "lon": -79.40, "radius_m": 400}]}
```
A station names every charge within its radius, so a station entered once names every later visit.

**Naming charge stops online.** `name_stations.py` looks up the charging station nearest each DC charge away from home and work and saves it in
`journeys.json` as a station (so every later visit is named too):

    python name_stations.py --data /srv/aa-bridge --dry-run     # what it would look up; nothing sent or written
    python name_stations.py --data /srv/aa-bridge               # look up and save (journeys.json.bak keeps the previous file)

It asks the Alternative Fuel Stations API of the National Laboratory of the Rockies (formerly NREL; `developer.nlr.gov`) first: network, station name,
address, DC plugs. It needs a free API key (https://developer.nlr.gov/signup/) in `NLR_API_KEY`, `--key` or `--key-file`; without one it uses `DEMO_KEY`
(a few lookups an hour). When that finds nothing within `--radius-m` (300 m), it asks OpenStreetMap (Overpass; no key). Each lookup sends that charge's
position (its own, or where the drive before it ended) to those services, once; home and work charges, conditioning and the sample are never sent. A spot
where both found nothing is remembered (`station_misses`) and not asked again. Charges without a position (from before the bridge kept one) are listed to
be named by hand. `--ac` includes AC charges away from home; `--places` names OpenStreetMap results that have no address. Tests: `tests/name_stations_test.py`.

**Sample.** "Add a sample trip" writes a simulated road trip to `<data>/sample/`: Wilmington, NC to Key West and back over ten days. Each way it
stops at Tesla Superchargers that take other makes and spends a night at a hotel in Jacksonville (10 kW overnight); in Key West it has five days on a
48 A level-2 station with a short drive each day. Real: the roads (OpenStreetMap, routed by OSRM) and the stations (the national alternative fuel
stations list), in `sample_trip.json`. Simulated: the speeds, the energy (a 2022 Lightning ER's road load, heating, A/C, climbs, regen), the DC charge
curves (`lightning_dc.py`, a port of the "Lightning fast charge simulator" model), the weather and the prices. It shows in the list marked *sample*, and counts in the totals while it is there. "Remove sample" deletes
`sample-*.json` from that folder and nothing else. The dashboard only accepts these two requests
from its own pages (they need a header another site's page cannot send).

The bar along the top has three tabs: **Trips** (the list and each trip's page), **Screenshots** and **Charge predictor**, and the light/dark switch (remembered in the browser).

**Screenshots** (the tab, with the count once there are some; `?shots`, which says how to take one while there are none): the pictures of the truck's screen, newest first and by day. Click one for full size;
Download saves it, Delete removes the file from `<data>/screenshot/` (the dashboard's only change to what the receiver stored). To handle several at once, tick
their boxes (shift-click ticks a run; each day's heading has Select day, and the bar at the top has All): the bar then downloads them as one zip
(`screenshots-<first day>-<last day>.zip`) or deletes them, after one confirmation.

**Charge predictor** (`?predict`): how a DC fast charge goes on a 2022–23 Lightning ER, from the start and stop %, the outside and battery temperatures,
the cable (liquid-cooled, uncooled, the NACS adapter) and an optional station kW or A limit: the time, the energy, power, battery % and temperatures over the charge,
the minutes per 10 % and what sets the current. It is `lightning_dc.py` (the simulator's model) behind `/api/predict`; it reads and stores nothing.

It listens on 127.0.0.1 by default. The documents are your driving history, so keep it off the public proxy. Add `#light` or `#dark` to the URL to force a theme.

## Importing a hand-kept charge log

`import_charge_log.py` turns a charge log kept in a spreadsheet (pasted as tab-separated text) into charge records the dashboard shows next to the bridge's own:

    python import_charge_log.py --log charge-log.tsv --data /srv/aa-bridge --home "Home A" --home "Home B" --work "Office" --clean

Columns, in order: date, location, odometer (mi), start %, end %, % added, time (hours or h:mm), kWh billed, cost/kWh, cost, DC fast cost, kWh to battery. `--home` and `--work` name the places (the first `--home` is Home 1); any other location is a public DC fast charger unless named with `--ac`. The records are `charge/log-<date>-<n>.json` with `"source": "log"`: the dashboard shows the date only (the log has no time of day) and what was paid, in place of the rate boxes. Running it again with `--clean` replaces them.
