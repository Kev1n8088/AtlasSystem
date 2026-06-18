import { useState, useEffect, useRef, useCallback } from 'react';
import ConnectionPanel from './components/ConnectionPanel';
import ControlPanel from './components/ControlPanel';
import TelemetryPanel from './components/TelemetryPanel';
import MapView from './components/MapView';
import PacketLog from './components/PacketLog';
import GroundStationPanel from './components/GroundStationPanel';
import RangeBar from './components/RangeBar';
import TrackerPanel from './components/TrackerPanel';
import LogPanel from './components/LogPanel';

const MAX_LOG = 200;
const MAX_TRAIL = 1000;

export default function App() {
  const [connected,   setConnected]   = useState(false);
  const [ports,       setPorts]       = useState([]);
  const [telem,       setTelem]       = useState(null);
  const [lastTelemMs, setLastTelemMs] = useState(null);
  const [gsStatus,    setGsStatus]    = useState({ acksEnabled: true, freq: 433000000 });
  const [log,         setLog]         = useState([]);
  const [trail,       setTrail]       = useState([]);
  const [lastGoodPos, setLastGoodPos] = useState(null);
  const [connError,   setConnError]   = useState('');
  const [theme,       setTheme]       = useState(() =>
    localStorage.getItem('atlas-theme') ?? 'dark'
  );
  const [gsLocation,  setGsLocation]  = useState(() => {
    try {
      const stored = localStorage.getItem('atlas-gs-location');
      return stored ? JSON.parse(stored) : null;
    } catch { return null; }
  });

  // Persist GS location
  useEffect(() => {
    if (gsLocation) localStorage.setItem('atlas-gs-location', JSON.stringify(gsLocation));
    else localStorage.removeItem('atlas-gs-location');
  }, [gsLocation]);

  // Apply theme to document root
  useEffect(() => {
    document.documentElement.setAttribute('data-theme', theme);
    localStorage.setItem('atlas-theme', theme);
  }, [theme]);

  // Append to packet log
  const addLog = useCallback((entry) => {
    setLog(prev => [...prev.slice(-(MAX_LOG - 1)), { ...entry, _ts: Date.now() }]);
  }, []);

  // ---------------------------------------------------------------------------
  // Serial event subscriptions
  // ---------------------------------------------------------------------------
  useEffect(() => {
    const offData = window.electronAPI.onData((data) => {
      if (data.type === 'telemetry') {
        setTelem(data);
        setLastTelemMs(Date.now());
        if (data.fix && data.lat != null && data.lon != null) {
          setTrail(prev => [...prev.slice(-(MAX_TRAIL - 1)), [data.lat, data.lon]]);
          setLastGoodPos([data.lat, data.lon]);
        }
      } else if (data.type === 'status' || data.type === 'pong') {
        setGsStatus(prev => ({
          acksEnabled: data.acks  ?? prev.acksEnabled,
          freq:        data.freq  ?? prev.freq,
        }));
      } else if (data.type === 'gs_status') {
        setGsStatus(prev => ({
          acksEnabled: data.acks ?? prev.acksEnabled,
          freq:        data.freq ?? prev.freq,
        }));
      } else if (data.type === 'ack_status') {
        setGsStatus(prev => ({ ...prev, acksEnabled: data.enabled ?? prev.acksEnabled }));
      } else if (data.type === 'freq_set') {
        setGsStatus(prev => ({ ...prev, freq: data.freq ?? prev.freq }));
      }
      addLog(data);
    });

    const offRaw = window.electronAPI.onRaw((line) => {
      addLog({ type: 'raw', text: line });
    });

    const offDisc = window.electronAPI.onDisconnected(() => {
      setConnected(false);
      addLog({ type: 'status', text: 'Disconnected' });
    });

    const offErr = window.electronAPI.onError((msg) => {
      setConnected(false);
      setConnError(msg);
      addLog({ type: 'error', text: msg });
    });

    return () => { offData(); offRaw(); offDisc(); offErr(); };
  }, [addLog]);

  // ---------------------------------------------------------------------------
  // Actions forwarded to child components
  // ---------------------------------------------------------------------------
  const onConnected = useCallback((portLabel) => {
    setConnected(true);
    setConnError('');
    setTelem(null);
    setTrail([]);
    setLastGoodPos(null);
    addLog({ type: 'status', text: `Connected to ${portLabel}` });
  }, [addLog]);

  const onDisconnected = useCallback(() => {
    setConnected(false);
    addLog({ type: 'status', text: 'Disconnected by user' });
  }, [addLog]);

  const send = useCallback((cmd) => {
    window.electronAPI.sendCommand(cmd);
    addLog({ type: 'raw', text: `> ${cmd}` });
  }, [addLog]);

  // ---------------------------------------------------------------------------
  // Render
  // ---------------------------------------------------------------------------
  return (
    <div className="app">
      {/* Header */}
      <header className="app-header">
        <h1>AtlasTracker GS</h1>
        {connected && telem && (
          <span className={`state-badge state-${telem.stateName ?? 'UNKNOWN'}`}>
            {telem.stateName ?? '?'}
          </span>
        )}
        {/* Push everything that follows to the right */}
        <div style={{ flex: 1 }} />
        <button
          className="theme-toggle"
          onClick={() => setTheme(t => t === 'dark' ? 'light' : 'dark')}
          title="Toggle light/dark mode"
        >
          {theme === 'dark' ? '☀ Light' : '☾ Dark'}
        </button>
        <div className="conn-badge">
          <div className={`conn-dot ${connected ? 'connected' : ''}`} />
          {connected ? 'Connected' : 'Disconnected'}
        </div>
      </header>

      {/* Body */}
      <div className="app-body">
        {/* Left sidebar */}
        <aside className="sidebar">
          <ConnectionPanel
            ports={ports}
            setPorts={setPorts}
            connected={connected}
            error={connError}
            onConnected={onConnected}
            onDisconnected={onDisconnected}
          />
          <ControlPanel
            connected={connected}
            gsStatus={gsStatus}
            send={send}
          />
          <GroundStationPanel
            gsLocation={gsLocation}
            setGsLocation={setGsLocation}
            telem={telem}
          />
          <LogPanel connected={connected} />
        </aside>

        {/* Right main area */}
        <main className="main-area">
          <TelemetryPanel telem={telem} lastTelemMs={lastTelemMs} />
          <RangeBar telem={telem} gsLocation={gsLocation} />
          <div className="map-wrapper">
            <MapView trail={trail} telem={telem} gsLocation={gsLocation} lastGoodPos={lastGoodPos} />
          </div>
          <PacketLog log={log} />
        </main>

        {/* Right sidebar — tracker USB + flight data */}
        <aside className="right-sidebar">
          <TrackerPanel />
        </aside>
      </div>
    </div>
  );
}
