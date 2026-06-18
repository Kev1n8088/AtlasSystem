import { useState, useEffect } from 'react';

// ---------------------------------------------------------------------------
// Channel table: A–Z, 100 kHz spacing, M (index 12) = 433.000 MHz
// ---------------------------------------------------------------------------
const CHANNELS = Array.from({ length: 26 }, (_, i) => {
  const letter = String.fromCharCode(65 + i);
  const hz     = 431800000 + i * 100000;
  const mhz    = (hz / 1e6).toFixed(1);
  return { letter, hz, mhz };
});

function freqToChannel(hz) {
  return CHANNELS.find(c => c.hz === hz) ?? null;
}

// ---------------------------------------------------------------------------
// Helpers (ported from FlightPanel)
// ---------------------------------------------------------------------------
function parseFlightList(text) {
  const flights = [];
  for (const line of text.split('\n')) {
    const m = line.match(/\[(\d+)]\s+Flight\s+#(\d+)\s+records=(\d+)\s+startMs=(\d+)\s+(\S+)/);
    if (m) {
      flights.push({
        index:    parseInt(m[1]),
        num:      parseInt(m[2]),
        records:  parseInt(m[3]),
        startMs:  parseInt(m[4]),
        complete: m[5] === 'complete',
      });
    }
  }
  return flights;
}

function downloadBlob(filename, text) {
  const blob = new Blob([text], { type: 'text/csv' });
  const url  = URL.createObjectURL(blob);
  const a    = document.createElement('a');
  a.href     = url;
  a.download = filename;
  a.click();
  URL.revokeObjectURL(url);
}

// Parse ECC column stats from a downloaded CSV.
// Returns { ok, corrected, failed } counts; ignores lines without an ecc column.
function parseEccStats(csv) {
  let ok = 0, corrected = 0, failed = 0;
  for (const line of csv.split('\n')) {
    const t = line.trim();
    if (!t || t.startsWith('#') || t.startsWith('type')) continue;
    const cols = t.split(',');
    if (cols.length < 17) continue;  // old format — no ecc column
    const ecc = parseInt(cols[cols.length - 1], 10);
    if      (ecc === 0) ok++;
    else if (ecc === 1) corrected++;
    else if (ecc === 2) failed++;
  }
  return { ok, corrected, failed };
}

// ---------------------------------------------------------------------------
// Component — self-contained tracker USB connection + flight operations
// ---------------------------------------------------------------------------
export default function TrackerPanel() {
  // Connection state
  const [ports,        setPorts]        = useState([]);
  const [selectedPort, setSelectedPort] = useState('');
  const [baud,         setBaud]         = useState('115200');
  const [connected,    setConnected]    = useState(false);
  const [connBusy,     setConnBusy]     = useState(false);
  const [connError,    setConnError]    = useState('');

  // Channel / frequency state
  const [trackerFreqHz, setTrackerFreqHz] = useState(433000000);
  const [freqInput,     setFreqInput]     = useState('');
  const [freqErr,       setFreqErr]       = useState('');

  // Flight state
  const [flights,     setFlights]     = useState(null);
  const [listing,     setListing]     = useState(false);
  const [downloading, setDownloading] = useState(null);
  const [dlProgress,  setDlProgress]  = useState(0);
  const [deleting,    setDeleting]    = useState(false);
  const [confirmDel,  setConfirmDel]  = useState(false);
  const [statusMsg,   setStatusMsg]   = useState('');

  // ---------------------------------------------------------------------------
  // Channel / frequency handlers
  // ---------------------------------------------------------------------------
  async function sendFreq(hz) {
    await window.electronAPI.trackerSend(`F${hz}`);
    setTrackerFreqHz(hz);
  }

  function handleChannelSelect(ch) {
    sendFreq(ch.hz);
  }

  function handleFreqSet() {
    const raw = freqInput.trim().replace(/[^0-9.]/g, '');
    const val = parseFloat(raw);
    if (isNaN(val)) { setFreqErr('Enter a frequency in MHz, e.g. 433.500'); return; }
    const hz = Math.round(val * 1e6);
    if (hz < 150_000_000 || hz > 960_000_000) { setFreqErr('Must be 150 – 960 MHz'); return; }
    setFreqErr('');
    sendFreq(hz);
    setFreqInput('');
  }

  // Port refresh
  async function refreshPorts() {
    try {
      const list = await window.electronAPI.listPorts();
      setPorts(list);
      if (list.length > 0 && !selectedPort) setSelectedPort(list[0].path);
    } catch (e) { console.error('listPorts:', e); }
  }
  useEffect(() => { refreshPorts(); }, []);

  // Tracker event subscriptions
  useEffect(() => {
    const offDisc = window.electronAPI.onTrackerDisconnected(() => setConnected(false));
    const offErr  = window.electronAPI.onTrackerError((msg) => {
      setConnected(false);
      setConnError(msg);
    });
    const offLine = window.electronAPI.onTrackerFlightLine((line) => {
      if (/^\d/.test(line)) setDlProgress(p => p + 1);
    });
    return () => { offDisc(); offErr(); offLine(); };
  }, []);

  // Auto-clear status
  useEffect(() => {
    if (!statusMsg) return;
    const t = setTimeout(() => setStatusMsg(''), 4000);
    return () => clearTimeout(t);
  }, [statusMsg]);

  // ---------------------------------------------------------------------------
  // Connection handlers
  // ---------------------------------------------------------------------------
  async function handleConnect() {
    if (!selectedPort) return;
    setConnBusy(true);
    setConnError('');
    try {
      const res = await window.electronAPI.trackerConnect(selectedPort, parseInt(baud));
      if (res?.error) throw new Error(res.error);
      setConnected(true);
    } catch (e) {
      setConnError(e.message);
    } finally {
      setConnBusy(false);
    }
  }

  async function handleDisconnect() {
    setConnBusy(true);
    try {
      await window.electronAPI.trackerDisconnect();
      setConnected(false);
    } finally {
      setConnBusy(false);
    }
  }

  // ---------------------------------------------------------------------------
  // Flight handlers
  // ---------------------------------------------------------------------------
  async function handleList() {
    setListing(true);
    setFlights(null);
    setStatusMsg('');
    try {
      const res = await window.electronAPI.trackerListFlights();
      if (res?.error) { setStatusMsg(`Error: ${res.error}`); return; }
      setFlights(parseFlightList(res?.text ?? ''));
    } catch (e) {
      setStatusMsg(`Error: ${e.message}`);
    } finally {
      setListing(false);
    }
  }

  async function handleDownload(flight) {
    setDownloading(flight.index);
    setDlProgress(0);
    setStatusMsg('');
    try {
      const res = await window.electronAPI.trackerDownloadFlight(flight.index);
      if (res?.error) { setStatusMsg(`Error: ${res.error}`); return; }
      const csv = res?.csv ?? '';
      if (!csv) { setStatusMsg('No data received.'); return; }
      downloadBlob(`flight_${flight.num}.csv`, csv);
      const { ok, corrected, failed } = parseEccStats(csv);
      const total = ok + corrected + failed;
      let msg = `Flight #${flight.num} saved (${total} records)`;
      if (corrected > 0) msg += ` — ${corrected} bit-error${corrected > 1 ? 's' : ''} corrected`;
      if (failed    > 0) msg += ` — ${failed} uncorrectable`;
      setStatusMsg(msg);
    } catch (e) {
      setStatusMsg(`Error: ${e.message}`);
    } finally {
      setDownloading(null);
      setDlProgress(0);
    }
  }

  async function handleDeleteAll() {
    setDeleting(true);
    setConfirmDel(false);
    setStatusMsg('');
    try {
      const res = await window.electronAPI.trackerDeleteAllFlights();
      if (res?.error) { setStatusMsg(`Error: ${res.error}`); return; }
      setFlights([]);
      setStatusMsg('All flights deleted.');
    } catch (e) {
      setStatusMsg(`Error: ${e.message}`);
    } finally {
      setDeleting(false);
    }
  }

  // ---------------------------------------------------------------------------
  // Render
  // ---------------------------------------------------------------------------
  return (
    <>
      {/* ---- Tracker USB connection ---- */}
      <div className="card">
        <div className="card-title">Tracker USB</div>

        {connError && <div className="error-banner" style={{ marginBottom: 8 }}>{connError}</div>}

        <div className="field">
          <label>Port</label>
          <div className="row">
            <select
              value={selectedPort}
              onChange={e => setSelectedPort(e.target.value)}
              disabled={connected}
              style={{ flex: 1 }}
            >
              {ports.length === 0 && <option value="">— no ports found —</option>}
              {ports.map(p => (
                <option key={p.path} value={p.path}>
                  {p.path}{p.manufacturer ? ` (${p.manufacturer})` : ''}
                </option>
              ))}
            </select>
            <button
              className="btn"
              style={{ padding: '5px 8px', flexShrink: 0 }}
              onClick={refreshPorts}
              disabled={connected}
              title="Refresh port list"
            >↺</button>
          </div>
        </div>

        <div className="field">
          <label>Baud rate</label>
          <select value={baud} onChange={e => setBaud(e.target.value)} disabled={connected}>
            {['9600','19200','38400','57600','115200','230400','460800','921600'].map(b => (
              <option key={b} value={b}>{b}</option>
            ))}
          </select>
        </div>

        {!connected ? (
          <button
            className="btn primary btn-full"
            onClick={handleConnect}
            disabled={connBusy || !selectedPort}
          >
            {connBusy ? 'Connecting…' : 'Connect'}
          </button>
        ) : (
          <button className="btn danger btn-full" onClick={handleDisconnect} disabled={connBusy}>
            {connBusy ? 'Disconnecting…' : 'Disconnect'}
          </button>
        )}
      </div>

      {/* ---- Channel / Frequency ---- */}
      {connected && (
        <div className="card">
          <div className="card-title">Channel / Frequency</div>
          <div style={{ fontSize: 11, color: 'var(--muted)', marginBottom: 8 }}>
            Current:{' '}
            <span className="mono text-blue">{(trackerFreqHz / 1e6).toFixed(3)} MHz</span>
            {freqToChannel(trackerFreqHz) && (
              <span style={{ color: 'var(--muted)' }}> — Ch {freqToChannel(trackerFreqHz).letter}</span>
            )}
          </div>

          <div style={{ fontSize: 10, color: 'var(--muted)', marginBottom: 4 }}>
            Quick channel select (100 kHz steps · M = 433.0 MHz)
          </div>
          <div className="channel-grid">
            {CHANNELS.map(ch => (
              <button
                key={ch.letter}
                className={`ch-btn${freqToChannel(trackerFreqHz)?.letter === ch.letter ? ' active' : ''}`}
                onClick={() => handleChannelSelect(ch)}
                title={`Ch ${ch.letter} — ${ch.mhz} MHz`}
              >
                {ch.letter}
              </button>
            ))}
          </div>

          <div className="field" style={{ marginTop: 8 }}>
            <label>Custom frequency (MHz)</label>
            <input
              type="text"
              placeholder="e.g. 433.500"
              value={freqInput}
              onChange={e => { setFreqInput(e.target.value); setFreqErr(''); }}
              onKeyDown={e => e.key === 'Enter' && handleFreqSet()}
            />
            {freqErr && <span style={{ color: 'var(--red)', fontSize: 10 }}>{freqErr}</span>}
          </div>
          <button
            className="btn primary btn-full"
            onClick={handleFreqSet}
            disabled={!freqInput}
          >
            Set Frequency
          </button>
        </div>
      )}

      {/* ---- Flight data ---- */}
      <div className="card">
        <div className="card-title">Flight Data</div>

        <p style={{ color: 'var(--muted)', fontSize: 10, marginBottom: 8, lineHeight: 1.5 }}>
          Connect the tracker via USB to list and download stored flights.
        </p>

        {statusMsg && (
          <div className="error-banner" style={{
            borderColor: statusMsg.startsWith('Error') ? 'var(--red)' : 'var(--green)',
            color:       statusMsg.startsWith('Error') ? 'var(--red)' : 'var(--green)',
            background:  statusMsg.startsWith('Error') ? undefined    : '#1a2e1a',
            marginBottom: 8,
          }}>
            {statusMsg}
          </div>
        )}

        <div className="btn-group" style={{ marginBottom: 8 }}>
          <button
            className="btn btn-full"
            onClick={handleList}
            disabled={!connected || listing || downloading != null || deleting}
          >
            {listing ? 'Listing…' : 'List Flights'}
          </button>
        </div>

        {flights === null && !listing && (
          <div className="flight-empty">Press "List Flights" to query tracker.</div>
        )}
        {flights !== null && flights.length === 0 && (
          <div className="flight-empty">No stored flights found.</div>
        )}
        {flights !== null && flights.length > 0 && (
          <div className="flight-list">
            {flights.map(f => (
              <div className="flight-item" key={f.index}>
                <div>
                  <div className="flight-info">#{f.num} &nbsp;[{f.index}]</div>
                  <div className="flight-meta">
                    {f.records} records &nbsp;·&nbsp;
                    <span style={{ color: f.complete ? 'var(--green)' : 'var(--yellow)' }}>
                      {f.complete ? 'complete' : 'partial'}
                    </span>
                  </div>
                </div>
                <button
                  className="btn primary"
                  style={{ padding: '3px 8px', fontSize: 10, flexShrink: 0 }}
                  onClick={() => handleDownload(f)}
                  disabled={!connected || downloading != null || deleting}
                >
                  {downloading === f.index ? `${dlProgress}/${f.records}` : '↓ CSV'}
                </button>
              </div>
            ))}
          </div>
        )}

        {downloading != null && (
          <div className="flight-download-progress">
            Downloading… {dlProgress} records received
          </div>
        )}

        {!confirmDel ? (
          <button
            className="btn danger btn-full"
            style={{ marginTop: 4 }}
            onClick={() => setConfirmDel(true)}
            disabled={!connected || downloading != null || deleting || listing}
          >
            {deleting ? 'Deleting…' : 'Delete All Flights'}
          </button>
        ) : (
          <div style={{ marginTop: 4 }}>
            <div style={{ fontSize: 11, color: 'var(--red)', marginBottom: 6 }}>
              This will erase all stored flights. Are you sure?
            </div>
            <div className="btn-group">
              <button className="btn danger btn-full" onClick={handleDeleteAll}>
                Yes, Delete All
              </button>
              <button className="btn btn-full" onClick={() => setConfirmDel(false)}>
                Cancel
              </button>
            </div>
          </div>
        )}
      </div>
    </>
  );
}
