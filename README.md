# Flight Radar for Pebble Time 2

Nearby planes on a radar that turns with you, over a map of highways and runways. Track a flight, or search by number or route.

<p>
  <img src="images/radar.png" width="200" alt="Radar">
  <img src="images/tracking.png" width="200" alt="Tracking a flight">
  <img src="images/find-number.png" width="200" alt="Find by flight number">
  <img src="images/find-route.png" width="200" alt="Find by route">
</p>

*Preview images with made-up flight data.*

## Install
**From the Pebble app store:** [_link ](https://apps.repebble.com/1cad8bc3b99548918c9338b6)

**From source, using CloudPebble:**
1. Create a new C project at [cloudpebble.repebble.com](https://cloudpebble.repebble.com).
2. Paste `src/c/radar.c` into the main C file.
3. Add a JavaScript file named `index.js` and paste in `src/pkjs/index.js`.
4. Apply the settings under **Build** below.
5. Build, then run on your phone with Developer Connection turned on in the Pebble app.

## Controls
| Button | Press | Hold |
|---|---|---|
| Up | zoom in | find by flight number |
| Select | next plane | track this plane |
| Down | zoom out | find by route |

## Build
Settings needed in CloudPebble (or in `package.json` for `pebble build`):

- Platform: emery
- App kind: watchapp
- Capability: location
- Message keys: `STATUS`, `PLANES`, `MAP`, `TRACK`

Set `DECLINATION_WEST` in `src/c/radar.c` for your area.

## Known limits
- The screen stays lit while the app is open, which uses more battery.
- Time remaining is a rough estimate.
- Some routes are missing or out of date. Route search only finds flights in the air.

## Data credits
- Live aircraft data: [adsb.lol](https://adsb.lol), ODbL 1.0 (free limit: 500 requests a day per IP)
- Routes: [adsbdb](https://www.adsbdb.com)
- Map: © [OpenStreetMap](https://www.openstreetmap.org/copyright) contributors
