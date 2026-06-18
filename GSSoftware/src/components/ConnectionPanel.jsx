import { useState, useEffect } from 'react';

export default function ConnectionPanel({
  ports, setPorts, connected, error, onConnected, onDisconnected,
}) {
  const [selectedPort, setSelectedPort] = useState('');
  const [baud,         setBaud]         = useState('115200');
  const [busy,         setBusy]         = useState(false);

  async function refreshPorts() {
    try {
      const list = await window.electronAPI.listPorts();
      setPorts(list);
      if (list.length > 0 && !selectedPort) setSelectedPort(list[0].path);
    } catch (e) {
      console.error('listPorts:', e);
    }
  }

  // Refresh on mount
  useEffect(() => { refreshPorts(); }, []);

  async function handleConnect() {
    if (!selectedPort) return;
    setBusy(true);
    try {
      const res = await window.electronAPI.connect(selectedPort, parseInt(baud));
      if (res?.error) throw new Error(res.error);
      onConnected(selectedPort);
    } catch (e) {
      console.error('connect:', e);
    } finally {
      setBusy(false);
    }
  }

  async function handleDisconnect() {
    setBusy(true);
    try {
      await window.electronAPI.disconnect();
      onDisconnected();
    } finally {
      setBusy(false);
    }
  }

  return (
    <div className="card">
      <div className="card-title">Connection</div>

      {error && <div className="error-banner">{error}</div>}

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
          >
            ↺
          </button>
        </div>
      </div>

      <div className="field">
        <label>Baud rate</label>
        <select
          value={baud}
          onChange={e => setBaud(e.target.value)}
          disabled={connected}
        >
          {['9600','19200','38400','57600','115200','230400','460800','921600'].map(b => (
            <option key={b} value={b}>{b}</option>
          ))}
        </select>
      </div>

      {!connected ? (
        <button
          className="btn primary btn-full"
          onClick={handleConnect}
          disabled={busy || !selectedPort}
        >
          {busy ? 'Connecting…' : 'Connect'}
        </button>
      ) : (
        <button
          className="btn danger btn-full"
          onClick={handleDisconnect}
          disabled={busy}
        >
          {busy ? 'Disconnecting…' : 'Disconnect'}
        </button>
      )}
    </div>
  );
}
