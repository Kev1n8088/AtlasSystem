import { useEffect, useRef } from 'react';

function typeLabel(type) {
  switch (type) {
    case 'telemetry': return 'TELEM';
    case 'status':    return 'STATUS';
    case 'pong':      return 'STATUS';
    case 'ack_status':return 'ACK';
    case 'freq_set':  return 'FREQ';
    case 'error':     return 'ERROR';
    default:          return 'RAW';
  }
}

function entryText(entry) {
  switch (entry.type) {
    case 'telemetry':
      {
        const battV = typeof entry.batteryV === 'number'
          ? entry.batteryV
          : (typeof entry.battery === 'number' ? entry.battery : null);
        const battRaw = typeof entry.batteryRaw === 'number' ? entry.batteryRaw : null;
        const battTxt = battV != null
          ? ` batt=${battV.toFixed(2)}V${battRaw != null ? `(${battRaw})` : ''}`
          : '';
      return `UID=${entry.uid} state=${entry.stateName} ` +
             `fix=${entry.fix ? 'Y' : 'N'} ` +
             (entry.fix ? `lat=${entry.lat?.toFixed(5)} lon=${entry.lon?.toFixed(5)} alt=${Math.round(entry.alt)}m ` : '') +
             `rssi=${entry.rssi} snr=${entry.snr}${battTxt}`;
      }
    case 'status':
    case 'pong':
      return `acks=${entry.acks} freq=${entry.freq != null ? (entry.freq / 1e6).toFixed(3) + ' MHz' : '?'}`;
    case 'ack_status':
      return `enabled=${entry.enabled}`;
    case 'freq_set':
      return `freq=${entry.freq != null ? (entry.freq / 1e6).toFixed(3) + ' MHz' : '?'}`;
    case 'error':
      return entry.msg ?? entry.text ?? '?';
    default:
      return entry.text ?? JSON.stringify(entry);
  }
}

function typeClass(type) {
  switch (type) {
    case 'telemetry': return 'telemetry';
    case 'status': case 'pong': case 'ack_status': case 'freq_set': return 'status';
    case 'error': return 'error';
    default: return 'raw';
  }
}

function fmtTs(ms) {
  const d = new Date(ms);
  const hh = String(d.getHours()).padStart(2,'0');
  const mm = String(d.getMinutes()).padStart(2,'0');
  const ss = String(d.getSeconds()).padStart(2,'0');
  const ms3 = String(d.getMilliseconds()).padStart(3,'0');
  return `${hh}:${mm}:${ss}.${ms3}`;
}

export default function PacketLog({ log }) {
  const bottomRef = useRef(null);

  useEffect(() => {
    bottomRef.current?.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  }, [log]);

  return (
    <div className="packet-log">
      {log.map((entry, i) => (
        <div className="log-entry" key={i}>
          <span className="log-ts">{entry._ts ? fmtTs(entry._ts) : ''}</span>
          <span className={`log-type ${typeClass(entry.type)}`}>{typeLabel(entry.type)}</span>
          <span className="log-body">{entryText(entry)}</span>
        </div>
      ))}
      <div ref={bottomRef} />
    </div>
  );
}
