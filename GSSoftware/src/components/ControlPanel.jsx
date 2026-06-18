import { useState } from 'react';

// ---------------------------------------------------------------------------
// Channel table: A–Z, 100 kHz spacing, M (index 12) = 433.000 MHz
// ---------------------------------------------------------------------------
const CHANNELS = Array.from({ length: 26 }, (_, i) => {
  const letter = String.fromCharCode(65 + i);   // A–Z
  const hz     = 431800000 + i * 100000;         // 431.8 – 434.3 MHz
  const mhz    = (hz / 1e6).toFixed(1);
  return { letter, hz, mhz };
});

function freqToChannel(hz) {
  return CHANNELS.find(c => c.hz === hz) ?? null;
}

export default function ControlPanel({ connected, gsStatus, send }) {
  const [freqInput, setFreqInput] = useState('');
  const [freqErr,   setFreqErr]   = useState('');

  function handleAcks(enable) {
    send(enable ? 'a' : 'd');
  }

  function handleChannelSelect(ch) {
    send(`f${ch.hz}`);
  }

  function handleFreqSet() {
    // Accept MHz input, e.g. "433.5" or "433500" (treated as MHz if < 960)
    const raw = freqInput.trim().replace(/[^0-9.]/g, '');
    const val = parseFloat(raw);
    if (isNaN(val)) { setFreqErr('Enter a frequency in MHz, e.g. 433.500'); return; }
    const hz = Math.round(val * 1e6);
    if (hz < 150_000_000 || hz > 960_000_000) {
      setFreqErr('Must be 150 – 960 MHz');
      return;
    }
    setFreqErr('');
    send(`f${hz}`);
    setFreqInput('');
  }

  function handlePing()   { send('p'); }
  function handleStatus() { send('?'); }

  const acks       = gsStatus.acksEnabled;
  const activeCh   = freqToChannel(gsStatus.freq);
  const currentMhz = (gsStatus.freq / 1e6).toFixed(3);

  return (
    <>
      {/* ACK control */}
      <div className="card">
        <div className="card-title">ACK Control</div>
        <p style={{ color: 'var(--muted)', fontSize: 11, marginBottom: 8, lineHeight: 1.5 }}>
          While ACKs are <b style={{ color: 'var(--green)' }}>enabled</b>, the tracker
          stays in PAD mode. <b style={{ color: 'var(--orange)' }}>Disable</b> to
          allow it to launch after 3&nbsp;missed&nbsp;ACKs.
        </p>
        <div className="btn-group">
          <button
            className={`btn btn-full ${acks ? 'success' : ''}`}
            onClick={() => handleAcks(true)}
            disabled={!connected}
          >
            {acks ? '● ACKs ON' : 'Enable ACKs'}
          </button>
          <button
            className={`btn btn-full ${!acks ? 'warn' : ''}`}
            onClick={() => handleAcks(false)}
            disabled={!connected}
          >
            {!acks ? '● ACKs OFF' : 'Disable ACKs'}
          </button>
        </div>
      </div>

      {/* Channel / Frequency */}
      <div className="card">
        <div className="card-title">Channel / Frequency</div>
        <div style={{ fontSize: 11, color: 'var(--muted)', marginBottom: 8 }}>
          Current:{' '}
          <span className="mono text-blue">{currentMhz} MHz</span>
          {activeCh && (
            <span style={{ color: 'var(--muted)' }}> — Ch {activeCh.letter}</span>
          )}
        </div>

        {/* A–Z quick-select grid */}
        <div style={{ fontSize: 10, color: 'var(--muted)', marginBottom: 4 }}>
          Quick channel select (100 kHz steps · M = 433.0 MHz)
        </div>
        <div className="channel-grid">
          {CHANNELS.map(ch => (
            <button
              key={ch.letter}
              className={`ch-btn${activeCh?.letter === ch.letter ? ' active' : ''}`}
              onClick={() => handleChannelSelect(ch)}
              disabled={!connected}
              title={`Ch ${ch.letter} — ${ch.mhz} MHz`}
            >
              {ch.letter}
            </button>
          ))}
        </div>

        {/* Custom MHz input */}
        <div className="field" style={{ marginTop: 8 }}>
          <label>Custom frequency (MHz)</label>
          <input
            type="text"
            placeholder="e.g. 433.500"
            value={freqInput}
            onChange={e => { setFreqInput(e.target.value); setFreqErr(''); }}
            onKeyDown={e => e.key === 'Enter' && handleFreqSet()}
            disabled={!connected}
          />
          {freqErr && <span style={{ color: 'var(--red)', fontSize: 10 }}>{freqErr}</span>}
        </div>
        <button
          className="btn primary btn-full"
          onClick={handleFreqSet}
          disabled={!connected || !freqInput}
        >
          Set Frequency
        </button>
      </div>

      {/* Utility */}
      <div className="card">
        <div className="card-title">Utility</div>
        <div className="btn-group">
          <button className="btn" onClick={handlePing}   disabled={!connected}>Ping GS</button>
          <button className="btn" onClick={handleStatus} disabled={!connected}>Status</button>
        </div>
      </div>
    </>
  );
}
