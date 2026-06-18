import { useState, useEffect, useRef } from 'react';

function fmtElapsed(s) {
  const m = Math.floor(s / 60);
  return `${m}:${String(s % 60).padStart(2, '0')}`;
}

export default function LogPanel({ connected }) {
  const [logging,   setLogging]   = useState(false);
  const [file,      setFile]      = useState(null);   // full path of active log
  const [count,     setCount]     = useState(0);
  const [elapsed,   setElapsed]   = useState(0);
  const [lastSaved, setLastSaved] = useState(null);   // { file, count, duration_ms }
  const [error,     setError]     = useState('');
  const startMsRef = useRef(null);
  const timerRef   = useRef(null);

  // Subscribe to log events from main process
  useEffect(() => {
    const offStatus = window.electronAPI.onLogStatus((s) => {
      setCount(s.count);
    });
    const offStopped = window.electronAPI.onLogStopped((s) => {
      setLogging(false);
      setFile(null);
      startMsRef.current = null;
      clearInterval(timerRef.current);
      if (s.error) {
        setError(`Log write error: ${s.error}`);
      } else {
        setLastSaved(s);
      }
    });
    return () => { offStatus(); offStopped(); };
  }, []);

  // Elapsed-time ticker
  useEffect(() => {
    clearInterval(timerRef.current);
    if (logging) {
      timerRef.current = setInterval(() => {
        if (startMsRef.current) {
          setElapsed(Math.floor((Date.now() - startMsRef.current) / 1000));
        }
      }, 1000);
    }
    return () => clearInterval(timerRef.current);
  }, [logging]);

  // Auto-clear recording state when port disconnects
  useEffect(() => {
    if (!connected && logging) {
      setLogging(false);
      setFile(null);
      startMsRef.current = null;
      clearInterval(timerRef.current);
    }
  }, [connected, logging]);

  async function handleStart() {
    setError('');
    const res = await window.electronAPI.startLog();
    if (res?.error) { setError(res.error); return; }
    setFile(res.file);
    setCount(0);
    setElapsed(0);
    startMsRef.current = Date.now();
    setLogging(true);
    setLastSaved(null);
  }

  async function handleStop() {
    setError('');
    const res = await window.electronAPI.stopLog();
    if (res?.error) { setError(res.error); return; }
    // onLogStopped will update the rest of the state
  }

  const basename = (p) => p ? p.replace(/\\/g, '/').split('/').pop() : '';

  return (
    <div className="card">
      <div className="card-title" style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
        Packet Logger
        {logging && (
          <span
            style={{
              color: 'var(--red)',
              fontSize: 10,
              animation: 'pulse 1.2s ease-in-out infinite',
            }}
          >
            ● REC
          </span>
        )}
      </div>

      {error && <div className="error-banner">{error}</div>}

      {logging ? (
        <>
          <div style={{
            fontSize: 10,
            color: 'var(--muted)',
            fontFamily: 'var(--mono)',
            marginBottom: 6,
            wordBreak: 'break-all',
            lineHeight: 1.4,
          }}>
            {basename(file)}
          </div>
          <div style={{ display: 'flex', gap: 16, marginBottom: 10, fontSize: 11 }}>
            <div>
              <span style={{ color: 'var(--muted)' }}>Records </span>
              <span style={{ color: 'var(--green)', fontFamily: 'var(--mono)', fontWeight: 600 }}>
                {count}
              </span>
            </div>
            <div>
              <span style={{ color: 'var(--muted)' }}>Time </span>
              <span style={{ fontFamily: 'var(--mono)' }}>{fmtElapsed(elapsed)}</span>
            </div>
          </div>
          <button className="btn danger btn-full" onClick={handleStop}>
            Stop Logging
          </button>
        </>
      ) : (
        <>
          {lastSaved && (
            <div style={{ fontSize: 10, color: 'var(--muted)', marginBottom: 8, lineHeight: 1.5 }}>
              <span style={{ color: 'var(--green)' }}>✓</span>
              {' '}Saved {lastSaved.count} record{lastSaved.count !== 1 ? 's' : ''}
              {lastSaved.duration_ms > 0 && (
                <> in {fmtElapsed(Math.floor(lastSaved.duration_ms / 1000))}</>
              )}
              <br />
              <span
                style={{ fontFamily: 'var(--mono)', wordBreak: 'break-all' }}
                title={lastSaved.file}
              >
                {basename(lastSaved.file)}
              </span>
            </div>
          )}
          {!lastSaved && (
            <p style={{ fontSize: 10, color: 'var(--muted)', marginBottom: 8, lineHeight: 1.5 }}>
              Logs telemetry packets to CSV in{' '}
              <span style={{ fontFamily: 'var(--mono)' }}>Documents/AtlasGS_Logs/</span>
            </p>
          )}
          <button
            className="btn primary btn-full"
            onClick={handleStart}
            disabled={!connected}
          >
            Start Logging
          </button>
        </>
      )}
    </div>
  );
}
