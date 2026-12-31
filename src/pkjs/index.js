// Runs on the phone: gets your location, asks adsb.lol for planes, sends them to the watch.
var MAXP = 8;
var here = null;
var busy = false;
var MAP_MAX = 1800;      // must match the watch code
var mapAt = null;        // where the current map was made
var mapBusy = false;

function word(out, v) {
  v = Math.max(0, Math.min(65535, Math.round(v || 0)));
  out.push(v >> 8, v & 255);
}

function chars(out, s, n) {
  s = (s || '').trim();
  for (var i = 0; i < n; i++) out.push(i < s.length ? s.charCodeAt(i) & 127 : 0);
}

function status(msg) { Pebble.sendAppMessage({ STATUS: msg }); }

function pack(list) {
  var planes = list.filter(function (a) {
    return typeof a.alt_baro === 'number' && typeof a.dst === 'number' && typeof a.dir === 'number';
  }).sort(function (a, b) { return a.dst - b.dst; }).slice(0, MAXP);

  var out = [planes.length];
  planes.forEach(function (a) {
    word(out, a.dir);            // direction from you
    word(out, a.dst * 10);       // distance, tenths of a nautical mile
    word(out, a.track);          // direction it is flying
    word(out, a.alt_baro / 100); // altitude, hundreds of feet
    word(out, a.gs);             // speed, knots
    chars(out, a.flight || a.r || '?', 8);
    chars(out, a.t, 4);
  });
  return out;
}

// ---------- map: highways and runways from OpenStreetMap ----------
function nmBetween(a, b) {
  var x = (b.lon - a.lon) * Math.cos(a.lat * Math.PI / 180) * 60, y = (b.lat - a.lat) * 60;
  return Math.sqrt(x * x + y * y);
}

function segDist(p, a, b) {
  var dx = b[0] - a[0], dy = b[1] - a[1], len = dx * dx + dy * dy;
  var t = len ? Math.max(0, Math.min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len)) : 0;
  var x = p[0] - a[0] - t * dx, y = p[1] - a[1] - t * dy;
  return Math.sqrt(x * x + y * y);
}

// drop points that barely change the shape (Douglas-Peucker)
function simplify(line, tol) {
  if (line.length < 3) return line;
  var far = 0, at = 0;
  for (var i = 1; i < line.length - 1; i++) {
    var d = segDist(line[i], line[0], line[line.length - 1]);
    if (d > far) { far = d; at = i; }
  }
  if (far <= tol) return [line[0], line[line.length - 1]];
  return simplify(line.slice(0, at + 1), tol).slice(0, -1).concat(simplify(line.slice(at), tol));
}

// OpenStreetMap splits one road into many pieces; glue them end to end
function join(lines) {
  var ends = {}, used = [], out = [];
  function key(p) { return p[0].toFixed(3) + ',' + p[1].toFixed(3); }
  lines.forEach(function (l, i) { (ends[key(l[0])] = ends[key(l[0])] || []).push(i); });
  var hasBefore = {};
  lines.forEach(function (l) { hasBefore[key(l[l.length - 1])] = true; });
  var order = lines.map(function (l, i) { return i; }).sort(function (a, b) {
    return (hasBefore[key(lines[a][0])] ? 1 : 0) - (hasBefore[key(lines[b][0])] ? 1 : 0);
  });
  order.forEach(function (i) {
    if (used[i]) return;
    used[i] = true;
    var chain = lines[i].slice(), next;
    do {
      next = (ends[key(chain[chain.length - 1])] || []).filter(function (j) { return !used[j]; })[0];
      if (next !== undefined) { used[next] = true; chain = chain.concat(lines[next].slice(1)); }
    } while (next !== undefined);
    out.push(chain);
  });
  return out;
}

function length(l) {
  var s = 0;
  for (var i = 1; i < l.length; i++) s += Math.hypot(l[i][0] - l[i - 1][0], l[i][1] - l[i - 1][1]);
  return s;
}

// is every part of this line already drawn? (the two sides of a highway look like one)
function covered(line, kept) {
  var probes = [];
  for (var i = 1; i < line.length; i++) {
    for (var t = 0; t <= 1; t += 0.25) {
      probes.push([line[i - 1][0] + t * (line[i][0] - line[i - 1][0]),
                   line[i - 1][1] + t * (line[i][1] - line[i - 1][1])]);
    }
  }
  return probes.every(function (p) {
    return kept.some(function (k) {
      for (var j = 1; j < k.length; j++) if (segDist(p, k[j - 1], k[j]) < 0.25) return true;
      return false;
    });
  });
}

function buildMap(elements, centre) {
  var runways = [], roads = [];
  var shrink = Math.cos(centre.lat * Math.PI / 180);
  elements.forEach(function (w) {
    if (!w.geometry || w.geometry.length < 2) return;
    var line = w.geometry.map(function (g) {      // nautical miles east, north of you
      return [(g.lon - centre.lon) * shrink * 60, (g.lat - centre.lat) * 60];
    });
    (w.tags && w.tags.aeroway ? runways : roads).push(line);
  });
  roads = join(roads).sort(function (a, b) { return length(b) - length(a); });

  var out = [], kept = [];
  function add(kind, line) {
    line = line.slice(0, 255);
    if (out.length + 2 + line.length * 4 > MAP_MAX) return;
    out.push(kind, line.length);
    line.forEach(function (p) {
      p.forEach(function (v) {
        var n = Math.max(-32000, Math.min(32000, Math.round(v * 20))) & 0xffff;
        out.push(n >> 8, n & 255);
      });
    });
  }
  runways.forEach(function (l) { add(1, simplify(l, 0.05)); });
  roads.forEach(function (l) {
    if (length(l) < 1) return;                    // skip ramps and stubs
    var s = simplify(l, 0.15);
    if (covered(s, kept)) return;
    kept.push(s);
    add(0, s);
  });
  return out;
}

function sendMap(bytes, tries) {
  Pebble.sendAppMessage({ MAP: bytes }, function () { console.log('map sent: ' + bytes.length + ' bytes'); },
    function () { if (tries < 5) setTimeout(function () { sendMap(bytes, tries + 1); }, 2000); });
}

function fetchMap() {
  if (!here || mapBusy) return;
  var centre = { lat: +here.lat, lon: +here.lon };
  if (mapAt && nmBetween(mapAt, centre) < 1) return;     // still good

  try {                                                  // reuse the saved map if we haven't moved
    var saved = JSON.parse(localStorage.getItem('map'));
    if (saved && nmBetween(saved.at, centre) < 0.3) { mapAt = saved.at; return sendMap(saved.bytes, 0); }
  } catch (e) {}

  mapBusy = true;
  var near = '(around:46000,' + centre.lat + ',' + centre.lon + ');';
  var q = '[out:json][timeout:25];(way["highway"="motorway"]' + near + 'way["aeroway"="runway"]' + near + ');out tags geom;';
  var x = new XMLHttpRequest();
  x.open('GET', 'https://overpass-api.de/api/interpreter?data=' + encodeURIComponent(q));
  x.timeout = 30000;
  x.onload = function () {
    mapBusy = false;
    if (x.status !== 200) return console.log('map error ' + x.status);
    try {
      var bytes = buildMap(JSON.parse(x.responseText).elements, centre);
      mapAt = centre;
      localStorage.setItem('map', JSON.stringify({ at: centre, bytes: bytes }));
      sendMap(bytes, 0);
    } catch (e) { console.log('map failed: ' + e); }
  };
  x.onerror = x.ontimeout = function () { mapBusy = false; console.log('map: no answer'); };
  x.send();
}

// ---------- tracking one flight ----------
var tracked = '';
var route = null;        // null = still looking, false = none listed
var lastText = '';
var trackBusy = '';

var queue = [], sending = false, nextAt = 0, lastGood = 0;

// space requests out, and back off if the server says so (429)
function getADSB(url, wanted, done) {
  queue.push({ url: url, wanted: wanted, done: done, tries: 0 });
  pump();
}

function pump() {
  if (sending || !queue.length) return;
  sending = true;
  setTimeout(function () {
    var job = queue.shift();
    if (!job.wanted()) { sending = false; job.done(-1, null); return pump(); }
    getJSON(job.url, function (code, data) {
      sending = false;
      nextAt = Date.now() + (code === 429 ? 8000 * (job.tries + 1) : 1500);
      if (code === 429 && job.tries < 2) { job.tries++; queue.unshift(job); }
      else job.done(code, data);
      pump();
    });
  }, Math.max(0, nextAt - Date.now()));
}

function getJSON(url, done) {
  var x = new XMLHttpRequest();
  x.open('GET', url);
  x.timeout = 8000;
  x.onload = function () {
    var data = null;
    try { data = JSON.parse(x.responseText); } catch (e) {}
    done(x.status, data);
  };
  x.onerror = x.ontimeout = function () { done(0, null); };
  x.send();
}

function compassPoint(a, b) {       // which way is b from a
  var east = (b.lon - a.lon) * Math.cos(a.lat * Math.PI / 180), north = b.lat - a.lat;
  var deg = (Math.atan2(east, north) * 180 / Math.PI + 360) % 360;
  return ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'][Math.round(deg / 45) % 8];
}

function greatCircle(a, b) {        // distance in nautical miles
  var r = Math.PI / 180;
  var h = Math.pow(Math.sin((b.lat - a.lat) * r / 2), 2) +
          Math.cos(a.lat * r) * Math.cos(b.lat * r) * Math.pow(Math.sin((b.lon - a.lon) * r / 2), 2);
  return 2 * 3440 * Math.asin(Math.sqrt(h));
}

function trackText(a) {
  // order: percent, route, cities, time left, lands at, where, stats
  var f = [-1, '', '', '', '', '', ''];
  var plane = { lat: a.lat, lon: a.lon };
  var me = { lat: +here.lat, lon: +here.lon };
  f[5] = Math.round(greatCircle(me, plane)) + ' nm ' + compassPoint(me, plane) + ' of you';
  f[6] = (a.alt_baro === 'ground' ? 'on the ground' : a.alt_baro + 'ft') + '  ' + Math.round(a.gs || 0) + 'kt';

  if (route === null) f[3] = 'Finding route';
  else if (route === false) f[3] = 'No route listed';
  else {
    var from = { lat: route.origin.latitude, lon: route.origin.longitude };
    var to = { lat: route.destination.latitude, lon: route.destination.longitude };
    var done = greatCircle(from, plane), left = greatCircle(plane, to);
    f[1] = route.origin.iata_code + ' > ' + route.destination.iata_code;
    f[2] = route.origin.municipality + ' to ' + route.destination.municipality;
    if (done + left > greatCircle(from, to) * 1.25 + 60) {
      f[3] = 'Route unsure';        // the plane is nowhere near this route
    } else {
      f[0] = Math.round(100 * done / (done + left));
      if (a.alt_baro !== 'ground' && a.gs > 100) {
        var mins = Math.round(left / a.gs * 60);
        var t = new Date(Date.now() + mins * 60000);
        f[3] = (mins >= 60 ? Math.floor(mins / 60) + 'h ' : '') + (mins % 60) + 'm left';
        f[4] = 'lands about ' + ((t.getHours() % 12) || 12) + ':' + ('0' + t.getMinutes()).slice(-2) +
               (t.getHours() < 12 ? ' AM' : ' PM');
      }
    }
  }
  return f.join('\n').slice(0, 155);
}

function sendTrack(text) {
  lastText = text;
  Pebble.sendAppMessage({ TRACK: text });
}

function updateTrack() {
  var call = tracked;
  if (!call || !here || trackBusy === call) return;
  trackBusy = call;
  getADSB('https://api.adsb.lol/v2/callsign/' + call,
    function () { return call === tracked; }, function (code, data) {
    if (trackBusy === call) trackBusy = '';
    if (call !== tracked) return;                     // you've moved on
    if (code !== 200 || !data) {
      if (trackText.last) return;                     // keep the last good screen
      return sendTrack('-1\n\n\nNo data\nretrying');
    }
    var a = (data.ac || []).filter(function (p) { return typeof p.lat === 'number'; })[0];
    if (!a) {
      trackText.last = null;
      var from = route && route.origin, to = route && route.destination;
      return sendTrack(['-1', route ? from.iata_code + ' > ' + to.iata_code : '',
        route ? from.municipality + ' to ' + to.municipality : '',
        'Not seen now', 'not flying or no signal', '', ''].join('\n'));
    }
    trackText.last = a;
    sendTrack(trackText(a));
  });
}

function startTrack(call) {
  tracked = call;
  route = null;
  trackText.last = null;
  if (!call) return fetchPlanes();
  updateTrack();
  getJSON('https://api.adsbdb.com/v0/callsign/' + call, function (code, data) {
    if (call !== tracked) return;
    var r = data && data.response && data.response.flightroute;
    route = r && r.origin && r.destination ? r : false;
    if (trackText.last) sendTrack(trackText(trackText.last));
    else updateTrack();
  });
}

// ---------- find flights between two airports (only ones in the air now) ----------
var AIRPORTS = {
  DTW:[42.21,-83.35], ORD:[41.98,-87.90], ATL:[33.64,-84.43], JFK:[40.64,-73.78], LGA:[40.78,-73.87],
  EWR:[40.69,-74.17], BOS:[42.36,-71.01], DCA:[38.85,-77.04], IAD:[38.95,-77.46], BWI:[39.18,-76.67],
  PHL:[39.87,-75.24], CLT:[35.21,-80.94], MCO:[28.43,-81.31], MIA:[25.79,-80.29], FLL:[26.07,-80.15],
  TPA:[27.98,-82.53], DFW:[32.90,-97.04], IAH:[29.98,-95.34], DEN:[39.86,-104.67], PHX:[33.43,-112.01],
  LAS:[36.08,-115.15], LAX:[33.94,-118.41], SFO:[37.62,-122.38], SEA:[47.45,-122.31], MSP:[44.88,-93.22],
  YYZ:[43.68,-79.63], LHR:[51.47,-0.45], CDG:[49.01,2.55], FRA:[50.04,8.56], AMS:[52.31,4.76],
  DXB:[25.25,55.36], DOH:[25.27,51.61], DEL:[28.57,77.10], BOM:[19.09,72.87]
};
var searchId = 0, searching = false, routes = {};

function point(code) { return { lat: AIRPORTS[code][0], lon: AIRPORTS[code][1] }; }

// spots along the flight path, to look for planes around each one
function along(a, b) {
  var r = Math.PI / 180;
  function vec(p) { return [Math.cos(p.lat * r) * Math.cos(p.lon * r), Math.cos(p.lat * r) * Math.sin(p.lon * r), Math.sin(p.lat * r)]; }
  var u = vec(a), v = vec(b), n = Math.min(8, Math.ceil(greatCircle(a, b) / 400) + 1), out = [];
  for (var i = 0; i < n; i++) {
    var t = i / (n - 1);
    var x = u[0] + t * (v[0] - u[0]), y = u[1] + t * (v[1] - u[1]), z = u[2] + t * (v[2] - u[2]);
    out.push({ lat: Math.atan2(z, Math.sqrt(x * x + y * y)) / r, lon: Math.atan2(y, x) / r });
  }
  return out;
}

function headingGap(p, track, to) {
  var r = Math.PI / 180, d = (to.lon - p.lon) * r;
  var want = Math.atan2(Math.sin(d) * Math.cos(to.lat * r),
    Math.cos(p.lat * r) * Math.sin(to.lat * r) - Math.sin(p.lat * r) * Math.cos(to.lat * r) * Math.cos(d)) / r;
  return Math.abs(((track - want) % 360 + 540) % 360 - 180);
}

function lookupRoute(call, done) {
  if (call in routes) return done(routes[call]);
  getJSON('https://api.adsbdb.com/v0/callsign/' + call, function (code, data) {
    var r = data && data.response && data.response.flightroute;
    var found = r && r.origin && r.destination ? r.origin.iata_code + r.destination.iata_code : '';
    if (code === 200 || code === 404) routes[call] = found;
    done(found);
  });
}

function search(fromCode, toCode) {
  var id = ++searchId;
  var from = point(fromCode), to = point(toCode), total = greatCircle(from, to);
  var spots = along(from, to), seen = {}, results = [], failed = 0;
  var title = fromCode + ' > ' + toCode;
  searching = true;

  function show(head) {
    Pebble.sendAppMessage({ TRACK: ('=' + head + results.map(function (r) { return '\n' + r; }).join('')).slice(0, 195) });
  }

  function scan(i) {
    if (id !== searchId) return;
    if (i === spots.length) return check(candidates(), 0);
    show('Scanning the path ' + (i + 1) + '/' + spots.length);
    getADSB('https://api.adsb.lol/v2/point/' + spots[i].lat.toFixed(3) + '/' + spots[i].lon.toFixed(3) + '/250',
      function () { return id === searchId; }, function (code, data) {
        if (code !== 200) failed++;
        ((data && data.ac) || []).forEach(function (a) { if (a.flight) seen[a.flight.trim()] = a; });
        scan(i + 1);                                             // the queue does the pacing
      });
  }

  // airline flights, in the air, near the path, pointing the right way
  function candidates() {
    return Object.keys(seen).map(function (call) {
      var a = seen[call];
      if (!/^[A-Z]{3}\d/.test(call) || typeof a.alt_baro !== 'number' || typeof a.lat !== 'number') return null;
      var p = { lat: a.lat, lon: a.lon }, done = greatCircle(from, p), left = greatCircle(p, to);
      if (done + left > total * 1.15 + 40) return null;
      var gap = headingGap(p, a.track || 0, to);
      if (gap > 50 && left > 60 && done > 60) return null;       // planes turn a lot near airports
      return { call: call, a: a, score: gap + (done + left - total) / 5,
               done: done, left: left };
    }).filter(Boolean).sort(function (x, y) { return x.score - y.score; }).slice(0, 40);
  }

  function check(list, i) {
    if (id !== searchId) return;
    if (i >= list.length || results.length === 5) {
      searching = false;
      return show(results.length ? title : failed ? 'Server busy, try again' : 'None found in the air');
    }
    if (i % 5 === 0) show('Checking ' + (i + 1) + ' of ' + list.length);
    var c = list[i];
    lookupRoute(c.call, function (found) {
      if (id !== searchId) return;
      if (found === fromCode + toCode) {
        var mins = c.a.gs > 100 ? Math.round(c.left / c.a.gs * 60) : 0;
        results.push(c.call + '|' + Math.round(100 * c.done / (c.done + c.left)) + '% there' +
          (mins ? ', ' + (mins >= 60 ? Math.floor(mins / 60) + 'h ' : '') + (mins % 60) + 'm left' : ''));
        show(title);
      }
      setTimeout(function () { check(list, i + 1); }, 300);
    });
  }

  scan(0);
}

Pebble.addEventListener('appmessage', function (e) {
  if (e.payload.TRACK === undefined) return;
  var msg = String(e.payload.TRACK);
  if (msg.charAt(0) === '?') {
    var from = msg.slice(1, 4), to = msg.slice(4, 7);
    if (AIRPORTS[from] && AIRPORTS[to]) search(from, to);
    return;
  }
  searchId++;                    // cancels a running search
  searching = false;
  startTrack(msg.replace(/[^A-Za-z0-9]/g, ''));
});

function fetchPlanes() {
  if (!here || busy || tracked || searching) return;
  busy = true;
  getADSB('https://api.adsb.lol/v2/point/' + here.lat + '/' + here.lon + '/25',
    function () { return !tracked && !searching; },
    function (code, data) {
      busy = false;
      if (code === 200 && data) {
        lastGood = Date.now();
        return Pebble.sendAppMessage({ PLANES: pack(data.ac || []) });
      }
      if (code === -1) return;                          // no longer wanted
      if (Date.now() - lastGood < 60000) return;        // one hiccup: keep the old planes on screen
      status(code === 429 ? 'Server busy, waiting' : code ? 'Data error ' + code : 'No internet');
    });
}

function locate() {
  navigator.geolocation.getCurrentPosition(function (p) {
    here = { lat: p.coords.latitude.toFixed(4), lon: p.coords.longitude.toFixed(4) };
    fetchPlanes();
    fetchMap();
  }, function () {
    if (!here) status('No location');
  }, { timeout: 15000, maximumAge: 60000 });
}

Pebble.addEventListener('ready', function () {
  locate();
  setInterval(function () { if (tracked) updateTrack(); else fetchPlanes(); }, 20000);   // 20 s: the free limit is 500 a day
  setInterval(locate, 60000);
});
