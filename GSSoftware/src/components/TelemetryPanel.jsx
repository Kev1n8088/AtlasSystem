import { useEffect, useState } from 'react';

// Map RSSI (typically -130 to -30 dBm) to 0–100 %
function rssiPct(rssi) {
  return Math.max(0, Math.min(100, ((rssi + 130) / 100) * 100));
}

// Map SNR (typically -20 to +10 dB) to 0–100 %
function snrPct(snr) {
  return Math.max(0, Math.min(100, ((snr + 20) / 30) * 100));
}

function barColor(pct) {
  if (pct > 60) return 'var(--green)';
  if (pct > 30) return 'var(--yellow)';
  return 'var(--red)';
}

function batteryVolts(telem) {
  if (typeof telem?.batteryV === 'number') return telem.batteryV;
  if (typeof telem?.battery === 'number') {
    if (telem.battery <= 10) return telem.battery;
    return 3.0 + (telem.battery / 255.0) * 2.0;
  }
  if (typeof telem?.batteryRaw === 'number') {
    return 3.0 + (telem.batteryRaw / 255.0) * 2.0;
  }
  return null;
}

function Cell({ label, value, unit }) {
  return (
    <div className="telem-cell">
      <span className="telem-label">{label}</span>
      <span className="telem-value">
        {value ?? <span style={{ color: 'var(--muted)' }}>—</span>}
        {unit && value != null && <span className="telem-unit"> {unit}</span>}
      </span>
    </div>
  );
}

export default function TelemetryPanel({ telem, lastTelemMs }) {
  const [staleSec, setStaleSec] = useState(null);

  useEffect(() => {
    if (!lastTelemMs) { setStaleSec(null); return; }
    const iv = setInterval(() => {
      setStaleSec(Math.floor((Date.now() - lastTelemMs) / 1000));
    }, 1000);
    return () => clearInterval(iv);
  }, [lastTelemMs]);

  if (!telem) {
    return (
      <div className="telem-bar">
        <span className="telem-nodata">
          {lastTelemMs == null ? 'Waiting for telemetry…' : 'No data'}
        </span>
        {lastTelemMs != null && (
          <div className="telem-cell" style={{ marginLeft: 'auto' }}>
            <span className="telem-label">Last RX</span>
            <span className="telem-value" style={{
              color: staleSec == null ? 'var(--muted)'
                   : staleSec >  30  ? 'var(--red)'
                   : staleSec >   5  ? 'var(--yellow)'
                   : 'var(--green)',
              fontSize: 13,
            }}>
              {staleSec != null ? `${staleSec}s ago` : '—'}
            </span>
          </div>
        )}
      </div>
    );
  }

  const rPct  = rssiPct(telem.rssi ?? -130);
  const sPct  = snrPct(telem.snr  ?? -20);
  const battV = batteryVolts(telem);

  return (
    <div className="telem-bar">
      <Cell label="UID"   value={telem.uid} />
      <Cell
        label="State"
        value={
          <span className={`state-badge state-${telem.stateName ?? 'UNKNOWN'}`}>
            {telem.stateName ?? '?'}
          </span>
        }
      />
      <Cell label="Fix"   value={telem.fix
        ? <span className="text-green">YES</span>
        : <span className="text-red">NO</span>}
      />
      <Cell label="SVs"   value={telem.sats} />
      <Cell label="PDOP"  value={telem.pdop != null && telem.pdop >= 0 ? telem.pdop.toFixed(1) : '—'} />
      <Cell label="Lat"   value={telem.lat  != null ? telem.lat.toFixed(6)  : '—'} unit="°" />
      <Cell label="Lon"   value={telem.lon  != null ? telem.lon.toFixed(6)  : '—'} unit="°" />
      <Cell label="Alt"   value={telem.alt  != null ? Math.round(telem.alt) : '—'} unit="m" />
      <Cell label="Battery" value={battV != null ? battV.toFixed(2) : '—'} unit="V" />

      {/* RSSI */}
      <div className="telem-cell">
        <span className="telem-label">RSSI</span>
        <span className="telem-value mono" style={{ fontSize: 13 }}>
          {telem.rssi ?? '—'} <span className="telem-unit">dBm</span>
        </span>
        <div className="signal-bar-track">
          <div className="signal-bar-fill" style={{ width: `${rPct}%`, background: barColor(rPct) }} />
        </div>
      </div>

      {/* SNR */}
      <div className="telem-cell">
        <span className="telem-label">SNR</span>
        <span className="telem-value mono" style={{ fontSize: 13 }}>
          {telem.snr ?? '—'} <span className="telem-unit">dB</span>
        </span>
        <div className="signal-bar-track">
          <div className="signal-bar-fill" style={{ width: `${sPct}%`, background: barColor(sPct) }} />
        </div>
      </div>

      {/* Last RX — always shown */}
      <div className="telem-cell" style={{ marginLeft: 'auto' }}>
        <span className="telem-label">Last RX</span>
        <span className="telem-value" style={{
          color: staleSec == null ? 'var(--muted)'
               : staleSec >  30  ? 'var(--red)'
               : staleSec >   5  ? 'var(--yellow)'
               : 'var(--green)',
          fontSize: 13,
        }}>
          {staleSec != null ? `${staleSec}s ago` : '—'}
        </span>
      </div>
    </div>
  );
}
