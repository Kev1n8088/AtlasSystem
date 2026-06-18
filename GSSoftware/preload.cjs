'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('electronAPI', {
  listPorts:         ()              => ipcRenderer.invoke('serial:list'),
  connect:           (path, baud)    => ipcRenderer.invoke('serial:connect', { path, baud }),
  disconnect:        ()              => ipcRenderer.invoke('serial:disconnect'),
  sendCommand:       (cmd)           => ipcRenderer.invoke('serial:send', cmd),

  // Flight data (requires direct USB connection to tracker)
  listFlights:       ()              => ipcRenderer.invoke('serial:listFlights'),
  downloadFlight:    (index)         => ipcRenderer.invoke('serial:downloadFlight', { index }),
  deleteAllFlights:  ()              => ipcRenderer.invoke('serial:deleteAllFlights'),

  // Tracker USB (separate physical connection for flight download)
  trackerSend:             (cmd)        => ipcRenderer.invoke('tracker:send', cmd),
  trackerConnect:          (path, baud) => ipcRenderer.invoke('tracker:connect', { path, baud }),
  trackerDisconnect:       ()           => ipcRenderer.invoke('tracker:disconnect'),
  trackerListFlights:      ()           => ipcRenderer.invoke('tracker:listFlights'),
  trackerDownloadFlight:   (index)      => ipcRenderer.invoke('tracker:downloadFlight', { index }),
  trackerDeleteAllFlights: ()           => ipcRenderer.invoke('tracker:deleteAllFlights'),

  // Packet logging
  startLog: () => ipcRenderer.invoke('log:start'),
  stopLog:  () => ipcRenderer.invoke('log:stop'),
  onLogStatus: (cb) => {
    const fn = (_, s) => cb(s);
    ipcRenderer.on('log:status', fn);
    return () => ipcRenderer.removeListener('log:status', fn);
  },
  onLogStopped: (cb) => {
    const fn = (_, s) => cb(s);
    ipcRenderer.on('log:stopped', fn);
    return () => ipcRenderer.removeListener('log:stopped', fn);
  },

  // Event subscriptions — each returns a cleanup function
  onData: (cb) => {
    const fn = (_, d) => cb(d);
    ipcRenderer.on('serial:data', fn);
    return () => ipcRenderer.removeListener('serial:data', fn);
  },
  onRaw: (cb) => {
    const fn = (_, l) => cb(l);
    ipcRenderer.on('serial:raw', fn);
    return () => ipcRenderer.removeListener('serial:raw', fn);
  },
  onDisconnected: (cb) => {
    const fn = () => cb();
    ipcRenderer.on('serial:disconnected', fn);
    return () => ipcRenderer.removeListener('serial:disconnected', fn);
  },
  onError: (cb) => {
    const fn = (_, m) => cb(m);
    ipcRenderer.on('serial:error', fn);
    return () => ipcRenderer.removeListener('serial:error', fn);
  },
  // Streamed lines during a flight dump (for progress reporting)
  onFlightLine: (cb) => {
    const fn = (_, l) => cb(l);
    ipcRenderer.on('serial:flight-line', fn);
    return () => ipcRenderer.removeListener('serial:flight-line', fn);
  },
  onTrackerDisconnected: (cb) => {
    const fn = () => cb();
    ipcRenderer.on('tracker:disconnected', fn);
    return () => ipcRenderer.removeListener('tracker:disconnected', fn);
  },
  onTrackerError: (cb) => {
    const fn = (_, m) => cb(m);
    ipcRenderer.on('tracker:error', fn);
    return () => ipcRenderer.removeListener('tracker:error', fn);
  },
  onTrackerFlightLine: (cb) => {
    const fn = (_, l) => cb(l);
    ipcRenderer.on('tracker:flight-line', fn);
    return () => ipcRenderer.removeListener('tracker:flight-line', fn);
  },
});
