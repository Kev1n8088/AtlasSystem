import { haversineDistance, forwardBearing, cardinalDir, fmtDistance } from '../utils/geo.js';

// ---------------------------------------------------------------------------
// RF propagation helpers (433 MHz, SX1262 −127 dBm, h_GS=2m, Hata suburban)
// d_max = d_current × 10^(linkMargin / pathLossExponent)
// ---------------------------------------------------------------------------
const SENSITIVITY_DBM    = -127;
const RESERVED_MARGIN_DB =   15;
const PAD_PWR_OFFSET_DB  =    8;
const FSPL_EXP = 20;      // free-space path loss exponent (dB/decade)
const HATA_EXP = 42.93;   // Okumura-Hata suburban 433 MHz, h_b=2m (dB/decade)

function computeRange(rssiDbm, distM, stateName) {
  if (rssiDbm == null || distM == null || distM < 10) return null;
  const effectiveRSSI = rssiDbm + (stateName === 'PAD' ? PAD_PWR_OFFSET_DB : 0);
  const linkMargin    = effectiveRSSI - (SENSITIVITY_DBM + RESERVED_MARGIN_DB);
  const d_km          = distM / 1000;
  return {
    linkMargin,
    padAdjusted: stateName === 'PAD',
    fsplM: linkMargin > 0 ? d_km * Math.pow(10, linkMargin / FSPL_EXP) * 1000 : null,
    hataM: linkMargin > 0 ? d_km * Math.pow(10, linkMargin / HATA_EXP) * 1000 : null,
  };
}

function marginColor(db) {
  if (db > 15) return 'var(--green)';
  if (db >  5) return 'var(--yellow)';
  if (db >= 0) return 'var(--orange)';
  return 'var(--red)';
}

function RCell({ label, value, unit, color }) {
  return (
    <div className="telem-cell">
      <span className="telem-label">{label}</span>
      <span className="telem-value" style={{ fontSize: 13, color: color ?? undefined }}>
        {value ?? <span style={{ color: 'var(--muted)' }}>—</span>}
        {unit && value != null && <span className="telem-unit"> {unit}</span>}
      </span>
    </div>
  );
}

// Renders only when gsLocation + GPS fix are both available.
export default function RangeBar({ gsLocation, telem }) {
  const hasFix = telem?.fix && telem?.lat != null && telem?.lon != null;
  if (!gsLocation || !hasFix) return null;

  const distM = haversineDistance(gsLocation.lat, gsLocation.lon, telem.lat, telem.lon);
  const bear  = forwardBearing(gsLocation.lat, gsLocation.lon, telem.lat, telem.lon);
  const range = telem?.rssi != null ? computeRange(telem.rssi, distM, telem.stateName) : null;

  return (
    <div className="range-bar">
      <span className="range-bar-label">GS</span>

      <RCell label="Distance" value={fmtDistance(distM)} />
      <RCell label="Bearing"  value={`${bear.toFixed(1)}° ${cardinalDir(bear)}`} />

      {range && (
        <>
          <div style={{ width: 1, height: 28, background: 'var(--border)', margin: '0 14px', flexShrink: 0 }} />

          <RCell
            label={range.padAdjusted ? 'Margin (+8 PAD)' : 'Link Margin'}
            value={`${range.linkMargin >= 0 ? '+' : ''}${range.linkMargin.toFixed(1)}`}
            unit="dB"
            color={marginColor(range.linkMargin)}
          />

          {range.fsplM != null ? (
            <>
              <RCell label="Free Space" value={fmtDistance(range.fsplM)} />
              <RCell label="Hata Sub."  value={fmtDistance(range.hataM)} />
              {distM < 1000 && (
                <span style={{ fontSize: 10, color: 'var(--muted)', alignSelf: 'center', marginLeft: 4 }}>
                  Hata extrapolated
                </span>
              )}
            </>
          ) : (
            <span style={{ fontSize: 11, color: 'var(--red)', alignSelf: 'center' }}>
              Below {RESERVED_MARGIN_DB} dB margin threshold
            </span>
          )}
        </>
      )}
    </div>
  );
}
