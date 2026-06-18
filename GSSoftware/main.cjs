'use strict';

const { app, BrowserWindow, ipcMain } = require('electron');
const path = require('path');
const fs   = require('fs');
const { SerialPort } = require('serialport');
const { ReadlineParser } = require('@serialport/parser-readline');

const isDev = process.env.NODE_ENV === 'development';

let mainWindow = null;
let activePort  = null;
let trackerPort = null;

// ---------------------------------------------------------------------------
// Flight capture state — two independent capture contexts
// ---------------------------------------------------------------------------
let captureMode        = null;  // GS radio port
let trackerCaptureMode = null;  // tracker USB port
// Shape: { type: 'list'|'dump'|'delete', lines: string[], resolve, timer }

// ---------------------------------------------------------------------------
// Packet logging state
// ---------------------------------------------------------------------------
let logState = null;
// Shape: { stream: WriteStream, file: string, count: number, startMs: number }

const LOG_CSV_HEADER =
  'wall_time,elapsed_ms,uid,state,stateName,fix,lat,lon,alt_m,pdop,sats,rssi_dbm,snr_db,battery_v,battery_raw,ack_sent\n';

function batteryVoltsFromRaw(raw) {
  if (raw == null || Number.isNaN(raw)) return null;
  return 3.0 + (raw / 255) * 2.0;
}

function batteryRawFromVolts(volts) {
  if (volts == null || Number.isNaN(volts)) return null;
  const clamped = Math.max(3.0, Math.min(5.0, volts));
  return Math.round(((clamped - 3.0) / 2.0) * 255);
}

function normalizeTelemetryBattery(t) {
  let batteryV = Number.isFinite(t.batteryV) ? t.batteryV : null;
  let batteryRaw = Number.isFinite(t.batteryRaw) ? t.batteryRaw : null;

  if (Number.isFinite(t.battery)) {
    if (t.battery > 10) {
      batteryRaw = batteryRaw ?? Math.round(t.battery);
      batteryV = batteryV ?? batteryVoltsFromRaw(batteryRaw);
    } else {
      batteryV = batteryV ?? t.battery;
      batteryRaw = batteryRaw ?? batteryRawFromVolts(batteryV);
    }
  }

  if (batteryV == null && batteryRaw != null) batteryV = batteryVoltsFromRaw(batteryRaw);
  if (batteryRaw == null && batteryV != null) batteryRaw = batteryRawFromVolts(batteryV);

  t.batteryV = batteryV;
  t.batteryRaw = batteryRaw;
  t.battery = batteryV;
  return t;
}

function writeTelemetryRow(t) {
  if (!logState) return;
  const wall    = new Date().toISOString();
  const elapsed = Date.now() - logState.startMs;
  const row = [
    wall, elapsed,
    t.uid, t.state, t.stateName,
    t.fix ? 1 : 0,
    t.lat  ?? '',
    t.lon  ?? '',
    t.alt  ?? '',
    t.pdop ?? '',
    t.sats ?? '',
    t.rssi ?? '',
    t.snr  ?? '',
    t.batteryV ?? '',
    t.batteryRaw ?? '',
    t.ackSent ? 1 : 0,
  ].join(',') + '\n';
  logState.stream.write(row);
  logState.count++;
  mainWindow?.webContents.send('log:status', {
    active: true, file: logState.file, count: logState.count, elapsed_ms: elapsed,
  });
}

function stopLog() {
  if (!logState) return null;
  const { stream, file, count, startMs } = logState;
  logState = null;
  stream.end();
  return { file, count, duration_ms: Date.now() - startMs };
}

// ---------------------------------------------------------------------------
// Text-mode telemetry parser — fallback before JSON mode is confirmed active.
// Parses lines like: "UID=5  State=PAD  Fix=YES  SVs=8  PDOP=2.1  Lat=35.1  Lon=-97.4  Alt=1500m  RSSI=-90dBm  SNR=5dB"
// ---------------------------------------------------------------------------
function parseTextLine(line) {
  const g = (re) => { const m = line.match(re); return m ? m[1] : null; };
  if (!g(/UID=(\d+)/)) return null;
  const stateMap = { PAD: 0, LAUNCHED: 1, LANDED: 2 };
  const stateName = g(/State=(\w+)/) ?? 'UNKNOWN';
  const fix = line.includes('Fix=YES');
  const battV = parseFloat(g(/Batt=([\d.]+)V/) ?? 'NaN');
  return {
    type:      'telemetry',
    uid:       parseInt(g(/UID=(\d+)/)   ?? '0'),
    state:     stateMap[stateName] ?? 3,
    stateName,
    fix,
    lat:       fix ? parseFloat(g(/Lat=([-\d.]+)/)  ?? 'NaN') : null,
    lon:       fix ? parseFloat(g(/Lon=([-\d.]+)/)  ?? 'NaN') : null,
    alt:       parseFloat(g(/Alt=([\d.]+)m/)         ?? 'NaN'),
    pdop:      parseFloat(g(/PDOP=([\d.]+)/)         ?? '-1'),
    sats:      parseInt(g(/SVs=(\d+)/)               ?? '0'),
    rssi:      parseInt(g(/RSSI=(-?\d+)dBm/)         ?? '0'),
    snr:       parseInt(g(/SNR=(-?\d+)dB/)           ?? '0'),
    battery:   Number.isFinite(battV) ? battV : null,
    batteryV:  Number.isFinite(battV) ? battV : null,
    batteryRaw:null,
    ackSent:   line.includes('[ACK sent]'),
  };
}

function handleSerialLine(line) {
  line = line.trim();
  if (!line) return;

  // Route to flight capture if active
  if (captureMode) {
    captureMode.lines.push(line);
    // Broadcast each line for download-progress UI
    mainWindow?.webContents.send('serial:flight-line', line);

    if (captureMode.type === 'dump' && line === '# end') {
      // Dump complete — resolve and clear before calling resolve
      clearTimeout(captureMode.timer);
      const { lines, resolve } = captureMode;
      captureMode = null;
      resolve({ csv: lines.join('\n') });
      return;
    }
    // For 'list' and 'delete', the timeout-based resolve drives completion
    return;
  }

  let parsed = null;
  try {
    parsed = JSON.parse(line);
  } catch {
    parsed = parseTextLine(line);
  }
  if (parsed) {
    if (parsed.type === 'telemetry') normalizeTelemetryBattery(parsed);
    mainWindow?.webContents.send('serial:data', parsed);
    if (logState && parsed.type === 'telemetry') writeTelemetryRow(parsed);
  } else {
    mainWindow?.webContents.send('serial:raw', line);
  }
}

// Tracker USB: raw lines (not telemetry, just flight data / commands)
function handleTrackerLine(line) {
  line = line.trim();
  if (!line) return;

  if (trackerCaptureMode) {
    trackerCaptureMode.lines.push(line);
    mainWindow?.webContents.send('tracker:flight-line', line);

    if (trackerCaptureMode.type === 'dump' && line === '# end') {
      clearTimeout(trackerCaptureMode.timer);
      const { lines, resolve } = trackerCaptureMode;
      trackerCaptureMode = null;
      resolve({ csv: lines.join('\n') });
      return;
    }
    return;
  }

  mainWindow?.webContents.send('tracker:raw', line);
}
function createWindow() {
  mainWindow = new BrowserWindow({
    width:           1300,
    height:          840,
    minWidth:        960,
    minHeight:       620,
    backgroundColor: '#0d1117',
    webPreferences: {
      preload:          path.join(__dirname, 'preload.cjs'),
      contextIsolation: true,
      nodeIntegration:  false,
      sandbox:          false,
    },
  });

  if (isDev) {
    mainWindow.loadURL('http://localhost:5173');
    mainWindow.webContents.openDevTools({ mode: 'detach' });
  } else {
    mainWindow.loadFile(path.join(__dirname, 'dist', 'index.html'));
  }

  mainWindow.on('closed', () => { mainWindow = null; });
}

app.whenReady().then(() => {
  createWindow();
  app.on('activate', () => { if (!mainWindow) createWindow(); });
});

app.on('window-all-closed', () => {
  if (activePort?.isOpen)  activePort.close();
  if (trackerPort?.isOpen) trackerPort.close();
  if (process.platform !== 'darwin') app.quit();
});

// ---------------------------------------------------------------------------
// IPC — Serial port management
// ---------------------------------------------------------------------------
ipcMain.handle('serial:list', async () => {
  const ports = await SerialPort.list();
  return ports.map(p => ({
    path:         p.path,
    manufacturer: p.manufacturer ?? '',
    friendlyName: p.friendlyName ?? p.path,
  }));
});

ipcMain.handle('serial:connect', async (_e, { path: portPath, baud = 115200 }) => {
  // Close existing connection if open
  if (activePort?.isOpen) {
    await new Promise(res => activePort.close(res));
    activePort = null;
  }

  return new Promise((resolve, reject) => {
    const port = new SerialPort({ path: portPath, baudRate: parseInt(baud), autoOpen: false });
    const parser = new ReadlineParser({ delimiter: '\n' });

    port.open(err => {
      if (err) { reject(err.message); return; }

      port.pipe(parser);
      parser.on('data', handleSerialLine);

      port.on('close', () => {
        activePort = null;
        const stopped = stopLog();
        if (stopped) mainWindow?.webContents.send('log:stopped', stopped);
        mainWindow?.webContents.send('serial:disconnected');
      });

      port.on('error', e => {
        mainWindow?.webContents.send('serial:error', e.message);
      });

      activePort = port;

      // After settling: enable JSON mode, then query status
      setTimeout(() => {
        if (port.isOpen) {
          port.write('j\n');
          setTimeout(() => { if (port.isOpen) port.write('?\n'); }, 300);
        }
      }, 600);

      resolve({ success: true });
    });
  });
});

ipcMain.handle('serial:disconnect', async () => {
  if (activePort?.isOpen) {
    await new Promise(res => activePort.close(res));
    activePort = null;
  }
  return { success: true };
});

ipcMain.handle('serial:send', (_e, cmd) => {
  if (!activePort?.isOpen) return { error: 'Not connected' };
  activePort.write(cmd + '\n');
  return { success: true };
});

// ---------------------------------------------------------------------------
// IPC — Flight data (connect tracker directly via USB to use these)
// ---------------------------------------------------------------------------
ipcMain.handle('serial:listFlights', async () => {
  if (!activePort?.isOpen) return { error: 'Not connected' };
  if (captureMode) return { error: 'Another operation in progress' };
  // 3 s timeout — flight list is short
  const promise = new Promise((resolve) => {
    captureMode = {
      type: 'list',
      lines: [],
      resolve: null,  // timeout-based; unused for early resolution
      timer: setTimeout(() => {
        const sess = captureMode;
        captureMode = null;
        resolve({ text: sess.lines.join('\n') });
      }, 3000),
    };
  });
  activePort.write('L\n');
  return promise;
});

ipcMain.handle('serial:downloadFlight', async (_e, { index }) => {
  if (!activePort?.isOpen) return { error: 'Not connected' };
  if (captureMode) return { error: 'Another operation in progress' };
  // 2-minute timeout for a full 3600-record flight
  const promise = new Promise((resolve) => {
    captureMode = {
      type: 'dump',
      lines: [],
      resolve,
      timer: setTimeout(() => {
        const sess = captureMode;
        captureMode = null;
        resolve({ csv: sess.lines.join('\n'), timedOut: true });
      }, 120000),
    };
  });
  activePort.write(`D${index}\n`);
  return promise;
});

ipcMain.handle('serial:deleteAllFlights', async () => {
  if (!activePort?.isOpen) return { error: 'Not connected' };
  if (captureMode) return { error: 'Another operation in progress' };
  // 10 s timeout — TOC sector erase + rewrite
  const promise = new Promise((resolve) => {
    captureMode = {
      type: 'delete',
      lines: [],
      resolve: null,
      timer: setTimeout(() => {
        const sess = captureMode;
        captureMode = null;
        resolve({ text: sess.lines.join('\n') });
      }, 10000),
    };
  });
  activePort.write('X\n');
  return promise;
});

// ---------------------------------------------------------------------------
// IPC — Tracker USB (separate physical port, used for flight download)
// ---------------------------------------------------------------------------
ipcMain.handle('tracker:send', (_e, cmd) => {
  if (!trackerPort?.isOpen) return { error: 'Not connected' };
  trackerPort.write(cmd + '\n');
  return { success: true };
});

ipcMain.handle('tracker:connect', async (_e, { path: portPath, baud = 115200 }) => {
  if (trackerPort?.isOpen) {
    await new Promise(res => trackerPort.close(res));
    trackerPort = null;
  }
  return new Promise((resolve) => {
    const port   = new SerialPort({ path: portPath, baudRate: parseInt(baud), autoOpen: false });
    const parser = new ReadlineParser({ delimiter: '\n' });
    port.open(err => {
      if (err) { resolve({ error: err.message }); return; }
      port.pipe(parser);
      parser.on('data', handleTrackerLine);
      port.on('close', () => {
        trackerPort = null;
        mainWindow?.webContents.send('tracker:disconnected');
      });
      port.on('error', e => {
        mainWindow?.webContents.send('tracker:error', e.message);
      });
      trackerPort = port;
      resolve({ success: true });
    });
  });
});

ipcMain.handle('tracker:disconnect', async () => {
  if (trackerPort?.isOpen) {
    await new Promise(res => trackerPort.close(res));
    trackerPort = null;
  }
  return { success: true };
});

ipcMain.handle('tracker:listFlights', async () => {
  if (!trackerPort?.isOpen) return { error: 'Not connected' };
  if (trackerCaptureMode) return { error: 'Another operation in progress' };
  const promise = new Promise((resolve) => {
    trackerCaptureMode = {
      type: 'list', lines: [], resolve: null,
      timer: setTimeout(() => {
        const sess = trackerCaptureMode;
        trackerCaptureMode = null;
        resolve({ text: sess.lines.join('\n') });
      }, 3000),
    };
  });
  trackerPort.write('L\n');
  return promise;
});

ipcMain.handle('tracker:downloadFlight', async (_e, { index }) => {
  if (!trackerPort?.isOpen) return { error: 'Not connected' };
  if (trackerCaptureMode) return { error: 'Another operation in progress' };
  const promise = new Promise((resolve) => {
    trackerCaptureMode = {
      type: 'dump', lines: [], resolve,
      timer: setTimeout(() => {
        const sess = trackerCaptureMode;
        trackerCaptureMode = null;
        resolve({ csv: sess.lines.join('\n'), timedOut: true });
      }, 120000),
    };
  });
  trackerPort.write(`D${index}\n`);
  return promise;
});

ipcMain.handle('tracker:deleteAllFlights', async () => {
  if (!trackerPort?.isOpen) return { error: 'Not connected' };
  if (trackerCaptureMode) return { error: 'Another operation in progress' };
  const promise = new Promise((resolve) => {
    trackerCaptureMode = {
      type: 'delete', lines: [], resolve: null,
      timer: setTimeout(() => {
        const sess = trackerCaptureMode;
        trackerCaptureMode = null;
        resolve({ text: sess.lines.join('\n') });
      }, 10000),
    };
  });
  trackerPort.write('X\n');
  return promise;
});

// ---------------------------------------------------------------------------
// IPC — Packet logging
// ---------------------------------------------------------------------------
ipcMain.handle('log:start', async () => {
  if (logState) return { error: 'Already logging' };
  const logDir = path.join(app.getPath('documents'), 'AtlasGS_Logs');
  try {
    await fs.promises.mkdir(logDir, { recursive: true });
  } catch (e) {
    return { error: `Cannot create log directory: ${e.message}` };
  }
  const stamp  = new Date().toISOString().replace(/[:.]/g, '-').slice(0, 19);
  const file   = path.join(logDir, `AtlasGS_${stamp}.csv`);
  const stream = fs.createWriteStream(file, { flags: 'w' });
  stream.write(LOG_CSV_HEADER);
  stream.on('error', (e) => {
    logState = null;
    mainWindow?.webContents.send('log:stopped', { error: e.message, file, count: 0, duration_ms: 0 });
  });
  logState = { stream, file, count: 0, startMs: Date.now() };
  return { file };
});

ipcMain.handle('log:stop', () => {
  const result = stopLog();
  if (!result) return { error: 'Not logging' };
  mainWindow?.webContents.send('log:stopped', result);
  return result;
});
