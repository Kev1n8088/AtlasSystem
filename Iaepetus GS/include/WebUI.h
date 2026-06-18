#pragma once
#include <pgmspace.h>

// ---------------------------------------------------------------------------
// INDEX_HTML — served from the WiFi soft-AP at http://192.168.4.1/
//
// Map:   Leaflet + OpenStreetMap tiles (loaded via phone's cellular data
//        while connected to the AP; graceful text fallback when unavailable).
// Data:  polls /data JSON endpoint every second.
// Phone: browser Geolocation API (GPS/network, no internet required).
// ---------------------------------------------------------------------------
static const char INDEX_HTML[] PROGMEM = R"WEBUI(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>Iaepetus GS</title>
<link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css" crossorigin="">
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#0d1117;color:#e6edf3;font-family:ui-monospace,'SF Mono','Fira Code',monospace;font-size:13px;-webkit-text-size-adjust:100%}
#hdr{background:#161b22;border-bottom:1px solid #30363d;padding:8px 12px;display:flex;align-items:center;gap:8px;position:sticky;top:0;z-index:1000}
#hdr h1{font-size:13px;font-weight:600;letter-spacing:.5px;white-space:nowrap}
#dot{width:8px;height:8px;border-radius:50%;background:#6e7681;flex-shrink:0;transition:background .4s}
.live{background:#3fb950!important;animation:blink 2s infinite}
.stale{background:#d29922!important}
.err{background:#f85149!important}
@keyframes blink{0%,100%{opacity:1}50%{opacity:.3}}
#badge{font-size:10px;padding:2px 7px;border-radius:4px;background:#21262d;border:1px solid #30363d;white-space:nowrap}
#last-ts{margin-left:auto;color:#6e7681;font-size:10px;white-space:nowrap}
#map{height:55vh;background:#1c2128}
#no-map{height:55vh;background:#1c2128;align-items:center;justify-content:center;color:#6e7681;font-size:12px;text-align:center;padding:20px;display:none;flex-direction:column;gap:6px}
#panel{padding:8px}
.row{display:flex;gap:6px;margin-bottom:6px;flex-wrap:wrap}
.card{background:#161b22;border:1px solid #30363d;border-radius:6px;padding:6px 10px;flex:1;min-width:80px;overflow:hidden}
.lbl{color:#6e7681;font-size:9px;text-transform:uppercase;letter-spacing:.5px;white-space:nowrap}
.val{font-size:14px;margin-top:2px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.g{color:#3fb950}.y{color:#d29922}.r{color:#f85149}.b{color:#58a6ff}.m{color:#6e7681}
#ctrl{padding:0 8px 12px;display:flex;gap:6px;align-items:center;flex-wrap:wrap}
.btn{background:#21262d;border:1px solid #30363d;color:#e6edf3;padding:7px 14px;border-radius:6px;font:inherit;font-size:11px;cursor:pointer;white-space:nowrap;-webkit-tap-highlight-color:transparent}
.btn:active{opacity:.7}
.on{background:#1a3a1f!important;border-color:#3fb950!important;color:#3fb950!important}
#freq-in{background:#0d1117;border:1px solid #30363d;color:#e6edf3;padding:7px 8px;border-radius:6px;font:inherit;font-size:11px;width:150px;-webkit-appearance:none}
</style>
</head>
<body>
<div id="hdr">
  <div id="dot"></div>
  <h1>Iaepetus GS</h1>
  <span id="badge">&#8212;</span>
  <span id="last-ts">No data</span>
</div>

<div id="map"></div>
<div id="no-map">
  <span>Map tiles require internet.</span>
  <span style="font-size:10px">Keep mobile data on while connected to this WiFi.</span>
</div>

<div id="panel">
  <div class="row">
    <div class="card"><div class="lbl">RSSI</div><div class="val" id="v-rssi">&#8212;</div></div>
    <div class="card"><div class="lbl">SNR</div><div class="val" id="v-snr">&#8212;</div></div>
    <div class="card"><div class="lbl">Fix</div><div class="val" id="v-fix">&#8212;</div></div>
    <div class="card"><div class="lbl">Sats</div><div class="val" id="v-sats">&#8212;</div></div>
    <div class="card"><div class="lbl">PDOP</div><div class="val" id="v-pdop">&#8212;</div></div>
  </div>
  <div class="row">
    <div class="card" style="flex:2"><div class="lbl">Distance</div><div class="val" id="v-dist">&#8212;</div></div>
    <div class="card" style="flex:2"><div class="lbl">Bearing</div><div class="val" id="v-bear">&#8212;</div></div>
  </div>
  <div class="row">
    <div class="card" style="flex:3;min-width:120px;cursor:pointer" onclick="copyCoords()" title="Tap to copy"><div class="lbl">Latitude &#x2398;</div><div class="val b" id="v-lat">&#8212;</div></div>
    <div class="card" style="flex:3;min-width:120px;cursor:pointer" onclick="copyCoords()" title="Tap to copy"><div class="lbl">Longitude &#x2398;</div><div class="val b" id="v-lon">&#8212;</div></div>
    <div class="card"><div class="lbl">Altitude</div><div class="val" id="v-alt">&#8212;</div></div>
  </div>
  <div class="row">
    <div class="card"><div class="lbl">Frequency</div><div class="val" id="v-freq">&#8212;</div></div>
    <div class="card"><div class="lbl">ACKs</div><div class="val" id="v-acks">&#8212;</div></div>
    <div class="card"><div class="lbl">UID</div><div class="val m" id="v-uid">&#8212;</div></div>
    <div class="card"><div class="lbl">Battery</div><div class="val" id="v-bat">&#8212;</div></div>
  </div>
</div>

<div id="ctrl">
  <button class="btn" id="btn-acks" onclick="toggleAcks()">ACKs: &#8212;</button>
  <input id="freq-in" type="number" placeholder="Freq MHz e.g. 433.000" step="0.001" min="150" max="960">
  <button class="btn" onclick="setFreq()">Set Freq</button>
  <button class="btn" id="btn-map" onclick="openMap()" style="display:none">&#x1F4CD; Open in Maps</button>
</div>

<script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js" crossorigin=""></script>
<script>
(function () {
  var map = null, trkMk = null, phoneMk = null;
  var hasL = (typeof L !== 'undefined');

  if (hasL) {
    map = L.map('map').setView([37, -98], 4);
    L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
      attribution: '&copy; <a href="https://osm.org/copyright">OSM</a>',
      maxZoom: 19
    }).addTo(map);
    document.getElementById('no-map').style.display = 'none';
  } else {
    document.getElementById('map').style.display = 'none';
    document.getElementById('no-map').style.display = 'flex';
  }

  function mkIcon(col) {
    return hasL ? L.divIcon({
      html: '<div style="width:14px;height:14px;border-radius:50%;background:' + col +
            ';border:2px solid #fff;box-shadow:0 0 6px ' + col + '80"></div>',
      iconSize: [14, 14], iconAnchor: [7, 7]
    }) : null;
  }

  // Phone location — requires HTTPS on iOS Safari; shows status if unavailable.
  if (navigator.geolocation) {
    set('v-dist', 'Waiting\u2026', 'm');
    set('v-bear', 'for GPS', 'm');
    navigator.geolocation.watchPosition(function (p) {
      phoneLat = p.coords.latitude; phoneLon = p.coords.longitude;
      updateNav();
      if (!hasL) return;
      var ll = [phoneLat, phoneLon];
      if (!phoneMk) {
        phoneMk = L.marker(ll, { icon: mkIcon('#388bfd') }).addTo(map)
                   .bindTooltip('You', { permanent: false });
      } else {
        phoneMk.setLatLng(ll);
      }
    }, function (err) {
      // code 1 = permission denied, 2 = unavailable, 3 = timeout
      set('v-dist', err.code === 1 ? 'Denied' : 'No GPS', 'm');
      set('v-bear', 'Need HTTPS', 'm');
    }, { enableHighAccuracy: true, maximumAge: 5000, timeout: 15000 });
  } else {
    set('v-dist', 'No GPS', 'm');
    set('v-bear', 'API', 'm');
  }

  var lastLat = null, lastLon = null, acksOn = false;
  var phoneLat = null, phoneLon = null;

  function set(id, txt, cls) {
    var e = document.getElementById(id);
    e.textContent = txt;
    if (cls !== undefined) e.className = 'val ' + cls;
  }

  function rssiCls(r) { return r > -90 ? 'g' : r > -105 ? 'y' : 'r'; }

  function haversine(la1, lo1, la2, lo2) {
    var R = 6371000, d2r = Math.PI / 180;
    var dLa = (la2 - la1) * d2r, dLo = (lo2 - lo1) * d2r;
    var a = Math.sin(dLa/2)*Math.sin(dLa/2) +
            Math.cos(la1*d2r)*Math.cos(la2*d2r)*Math.sin(dLo/2)*Math.sin(dLo/2);
    return R * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1-a));
  }

  function calcBearing(la1, lo1, la2, lo2) {
    var d2r = Math.PI / 180, dLo = (lo2 - lo1) * d2r;
    var y = Math.sin(dLo) * Math.cos(la2 * d2r);
    var x = Math.cos(la1*d2r)*Math.sin(la2*d2r) - Math.sin(la1*d2r)*Math.cos(la2*d2r)*Math.cos(dLo);
    return (Math.atan2(y, x) * 180 / Math.PI + 360) % 360;
  }

  function fmtDist(m) {
    return m < 1000 ? m.toFixed(0) + '\u00a0m' : (m / 1000).toFixed(2) + '\u00a0km';
  }

  function fmtBearing(deg) {
    var dirs = ['N','NE','E','SE','S','SW','W','NW'];
    return deg.toFixed(0) + '\u00b0\u00a0' + dirs[Math.round(deg / 45) % 8];
  }

  function batteryVolts(d) {
    if (typeof d.battery === 'number') {
      if (d.battery <= 10) return d.battery; // new firmware sends volts
      return 3.0 + (d.battery / 255.0) * 2.0; // legacy raw byte payload
    }
    if (typeof d.batteryRaw === 'number') {
      return 3.0 + (d.batteryRaw / 255.0) * 2.0;
    }
    return null;
  }

  function updateNav() {
    if (lastLat === null) return;
    // Show Open in Maps as soon as we have tracker coords — no phone GPS needed.
    document.getElementById('btn-map').style.display = '';
    if (phoneLat === null) return;
    set('v-dist', fmtDist(haversine(phoneLat, phoneLon, lastLat, lastLon)));
    set('v-bear', fmtBearing(calcBearing(phoneLat, phoneLon, lastLat, lastLon)));
  }

  function openMap() {
    if (lastLat === null) return;
    // maps:// opens Apple Maps on iOS; falls back gracefully on other platforms
    window.location.href = 'maps://?q=Rocket&ll=' + lastLat.toFixed(6) + ',' + lastLon.toFixed(6);
  }

  function copyCoords() {
    if (lastLat === null) return;
    var txt = lastLat.toFixed(6) + ', ' + lastLon.toFixed(6);
    function flash() {
      var prev = document.getElementById('v-lat').textContent;
      set('v-lat', 'Copied!', 'g');
      setTimeout(function () { set('v-lat', prev, 'b'); }, 1400);
    }
    if (navigator.clipboard && window.isSecureContext) {
      navigator.clipboard.writeText(txt).then(flash).catch(function () { prompt('Copy:', txt); });
    } else {
      var ta = document.createElement('textarea');
      ta.value = txt; ta.style.cssText = 'position:fixed;opacity:0';
      document.body.appendChild(ta); ta.focus(); ta.select();
      try { document.execCommand('copy'); flash(); } catch(e) { prompt('Copy:', txt); }
      document.body.removeChild(ta);
    }
  }

  function poll() {
    fetch('/data', { cache: 'no-store' })
      .then(function (r) { return r.json(); })
      .then(function (d) {
        if (!d.valid) {
          document.getElementById('dot').className = '';
          document.getElementById('last-ts').textContent = 'Waiting\u2026';
          return;
        }

        var dot = document.getElementById('dot');
        dot.className = d.age_ms < 8000 ? 'live' : d.age_ms < 25000 ? 'stale' : 'err';
        var ageS = d.age_ms / 1000;
        document.getElementById('last-ts').textContent =
          ageS < 2 ? 'Live' : ageS < 60 ? ageS.toFixed(0) + 's ago' : Math.floor(ageS / 60) + 'm ago';

        // State badge
        var b = document.getElementById('badge');
        b.textContent = d.stateName;
        var sc = {
          0: ['#21262d', '#30363d', '#e6edf3'],
          1: ['#2d1f00', '#d29922', '#d29922'],
          2: ['#1a3a1f', '#3fb950', '#3fb950']
        };
        var c = sc[d.state] || sc[0];
        b.style.cssText = 'font-size:10px;padding:2px 7px;border-radius:4px;background:' +
          c[0] + ';border:1px solid ' + c[1] + ';color:' + c[2];

        set('v-rssi', d.rssi + ' dBm', rssiCls(d.rssi));
        set('v-snr',  d.snr  + ' dB');
        set('v-sats', d.sats);
        set('v-pdop', d.pdop !== null ? d.pdop.toFixed(1) : '\u2014');
        set('v-alt',  d.alt.toFixed(0) + ' m');
        set('v-freq', (d.freq / 1e6).toFixed(3) + ' MHz');
        set('v-uid',  d.uid, 'm');
        var battV = batteryVolts(d);
        set('v-bat',  battV !== null ? battV.toFixed(2) + ' V' : '\u2014');

        acksOn = d.acks;
        set('v-acks', d.acks ? 'ON' : 'OFF', d.acks ? 'g' : 'y');
        var ab = document.getElementById('btn-acks');
        ab.textContent = 'ACKs: ' + (d.acks ? 'ON' : 'OFF');
        ab.className = 'btn' + (d.acks ? ' on' : '');

        // Fix — keep last known position across fix loss
        if (d.fix) {
          lastLat = d.lat; lastLon = d.lon;
          set('v-fix', 'YES', 'g');
        } else {
          set('v-fix', 'NO' + (lastLat !== null ? ' (last)' : ''), 'r');
        }
        updateNav();

        if (lastLat !== null) {
          var stale = d.fix ? '' : ' *';
          set('v-lat', lastLat.toFixed(6) + stale, 'b');
          set('v-lon', lastLon.toFixed(6) + stale, 'b');

          if (hasL) {
            var ll = [lastLat, lastLon];
            var popup = '<b>' + d.stateName + '</b><br>' +
              lastLat.toFixed(6) + ', ' + lastLon.toFixed(6) + '<br>' +
              'Alt: ' + d.alt.toFixed(0) + ' m &nbsp; RSSI: ' + d.rssi + ' dBm' +
              (d.fix ? '' : '<br><i style="color:#6e7681">Last known position</i>');
            if (!trkMk) {
              trkMk = L.marker(ll, { icon: mkIcon('#f85149') }).addTo(map).bindPopup(popup);
              map.setView(ll, 15);
            } else {
              trkMk.setLatLng(ll).setPopupContent(popup);
            }
          }
        }
      })
      .catch(function () {
        document.getElementById('dot').className = 'err';
      });
  }

  function toggleAcks() {
    fetch('/acks?on=' + (acksOn ? '0' : '1'))
      .then(function () { poll(); })
      .catch(function () {});
  }

  function setFreq() {
    var v = parseFloat(document.getElementById('freq-in').value);
    if (isNaN(v) || v < 150 || v > 960) return;
    fetch('/freq?hz=' + Math.round(v * 1e6))
      .then(function () { poll(); })
      .catch(function () {});
    document.getElementById('freq-in').value = '';
  }

  // Expose to onclick= attributes
  window.toggleAcks = toggleAcks;
  window.setFreq    = setFreq;
  window.openMap    = openMap;
  window.copyCoords = copyCoords;

  poll();
  setInterval(poll, 1000);
}());
</script>
</body>
</html>
)WEBUI";
