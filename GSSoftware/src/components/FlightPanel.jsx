import { useState, useEffect, useCallback } from 'react';

// Parse the plain-text flight list from the tracker:
// "  [0]  Flight #1  records=3600  startMs=12345  complete"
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

export default function FlightPanel({ connected }) {
  const [flights,      setFlights]      = useState(null);   // null = not yet fetched
  const [listing,      setListing]      = useState(false);
  const [downloading,  setDownloading]  = useState(null);   // index being downloaded
  const [dlProgress,   setDlProgress]   = useState(0);      // record count received
  const [deleting,     setDeleting]     = useState(false);
  const [confirmDel,   setConfirmDel]   = useState(false);
  const [statusMsg,    setStatusMsg]    = useState('');

  // Track download progress via streamed lines
  useEffect(() => {
    if (!window.electronAPI.onFlightLine) return;
    const off = window.electronAPI.onFlightLine((line) => {
      // Count data rows (lines that start with a digit)
      if (/^\d/.test(line)) setDlProgress(p => p + 1);
    });
    return off;
  }, []);

  // Clear status after 4s
  useEffect(() => {
    if (!statusMsg) return;
    const t = setTimeout(() => setStatusMsg(''), 4000);
    return () => clearTimeout(t);
  }, [statusMsg]);

  async function handleList() {
    setListing(true);
    setFlights(null);
    setStatusMsg('');
    try {
      const res = await window.electronAPI.listFlights();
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
      const res = await window.electronAPI.downloadFlight(flight.index);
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
      const res = await window.electronAPI.deleteAllFlights();
      if (res?.error) { setStatusMsg(`Error: ${res.error}`); return; }
      setFlights([]);
      setStatusMsg('All flights deleted.');
    } catch (e) {
      setStatusMsg(`Error: ${e.message}`);
    } finally {
      setDeleting(false);
    }
  }

  return (
    <div className="card">
      <div className="card-title">Flight Data</div>

      <p style={{ color: 'var(--muted)', fontSize: 10, marginBottom: 8, lineHeight: 1.5 }}>
        Connect directly to the tracker (USB) to list and download stored flights.
      </p>

      {statusMsg && (
        <div className="error-banner" style={{
          borderColor: statusMsg.startsWith('Error') ? 'var(--red)' : 'var(--green)',
          color:       statusMsg.startsWith('Error') ? 'var(--red)' : 'var(--green)',
          background:  statusMsg.startsWith('Error') ? undefined : '#1a2e1a',
        }}>
          {statusMsg}
        </div>
      )}

      {/* Action row */}
      <div className="btn-group" style={{ marginBottom: 8 }}>
        <button
          className="btn btn-full"
          onClick={handleList}
          disabled={!connected || listing || downloading != null || deleting}
        >
          {listing ? 'Listing…' : 'List Flights'}
        </button>
      </div>

      {/* Flight list */}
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
                <div className="flight-info">
                  #{f.num} &nbsp;[{f.index}]
                </div>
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
                {downloading === f.index
                  ? `${dlProgress}/${f.records}`
                  : '↓ CSV'}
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

      {/* Delete all */}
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
  );
}
