import { useState } from 'react';

export default function GroundStationPanel({ gsLocation, setGsLocation, telem }) {
  const [editing,  setEditing]  = useState(false);
  const [latInput, setLatInput] = useState('');
  const [lonInput, setLonInput] = useState('');
  const [err,      setErr]      = useState('');

  const hasFix = telem?.fix && telem?.lat != null && telem?.lon != null;

  function handleSet() {
    const lat = parseFloat(latInput);
    const lon = parseFloat(lonInput);
    if (isNaN(lat) || lat < -90  || lat > 90)  { setErr('Latitude must be −90 to 90');   return; }
    if (isNaN(lon) || lon < -180 || lon > 180) { setErr('Longitude must be −180 to 180'); return; }
    setErr('');
    setGsLocation({ lat, lon });
    setLatInput('');
    setLonInput('');
    setEditing(false);
  }

  function handleUseCurrent() {
    if (!hasFix) return;
    setGsLocation({ lat: telem.lat, lon: telem.lon });
    setLatInput('');
    setLonInput('');
    setErr('');
    setEditing(false);
  }

  function handleClear() {
    setGsLocation(null);
    setEditing(false);
    setErr('');
  }

  function openEdit() {
    setLatInput(gsLocation.lat.toFixed(6));
    setLonInput(gsLocation.lon.toFixed(6));
    setEditing(true);
    setErr('');
  }

  // ---- Location is set and not being edited ----
  if (gsLocation && !editing) {
    return (
      <div className="card">
        <div className="card-title">Ground Station</div>
        <div style={{ fontSize: 11, color: 'var(--green)', fontFamily: 'var(--mono)', marginBottom: 6 }}>
          ● {gsLocation.lat.toFixed(6)}, {gsLocation.lon.toFixed(6)}
        </div>
        <p style={{ fontSize: 10, color: 'var(--muted)', marginBottom: 10, lineHeight: 1.5 }}>
          Bearing, distance and range estimates shown in the strip below the telemetry bar.
        </p>
        <div className="btn-group">
          <button className="btn" style={{ flex: 1 }} onClick={openEdit}>Change</button>
          <button className="btn danger" style={{ flex: 1 }} onClick={handleClear}>Clear</button>
        </div>
      </div>
    );
  }

  // ---- Input form ----
  return (
    <div className="card">
      <div className="card-title">Ground Station</div>
      <p style={{ color: 'var(--muted)', fontSize: 11, marginBottom: 10, lineHeight: 1.5 }}>
        Set the ground station location to enable the range bar below the telemetry strip.
      </p>

      <div className="field">
        <label>Latitude</label>
        <input
          type="number"
          placeholder="e.g. 38.5000"
          value={latInput}
          onChange={e => setLatInput(e.target.value)}
          step="any"
        />
      </div>
      <div className="field">
        <label>Longitude</label>
        <input
          type="number"
          placeholder="e.g. -96.0000"
          value={lonInput}
          onChange={e => setLonInput(e.target.value)}
          step="any"
        />
      </div>

      {err && <div className="error-banner" style={{ marginBottom: 8 }}>{err}</div>}

      <div className="btn-group">
        <button className="btn primary btn-full" onClick={handleSet}>Set Location</button>
        {hasFix && (
          <button
            className="btn btn-full"
            onClick={handleUseCurrent}
            title="Use the rocket's current GPS position as the ground station"
          >
            Use Current Fix
          </button>
        )}
        {editing && (
          <button className="btn btn-full" onClick={() => setEditing(false)}>Cancel</button>
        )}
      </div>
    </div>
  );
}
