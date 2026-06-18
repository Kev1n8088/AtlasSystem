import { useEffect, useRef } from 'react';
import { MapContainer, TileLayer, CircleMarker, Polyline, useMap } from 'react-leaflet';

// Default center: continental US
const DEFAULT_CENTER = [38.5, -96.0];
const DEFAULT_ZOOM   = 4;

// Fly the map to a new center whenever the fix-valid position changes
function FlyController({ center }) {
  const map    = useRef(null);
  const leaflet = useMap();
  const prev   = useRef(null);

  useEffect(() => {
    if (!center) return;
    const [lat, lon] = center;
    if (isNaN(lat) || isNaN(lon)) return;
    // Fly only on first fix or when moved >50 m (rough check)
    const dist = prev.current
      ? Math.hypot(lat - prev.current[0], lon - prev.current[1])
      : Infinity;
    if (dist > 0.0005 || !prev.current) {
      const zoom = Math.max(leaflet.getZoom(), 14);
      leaflet.flyTo([lat, lon], zoom, { duration: 1.2 });
      prev.current = [lat, lon];
    }
  }, [center, leaflet]);

  return null;
}

export default function MapView({ trail, telem, gsLocation, lastGoodPos }) {
  const hasFix    = telem?.fix && telem?.lat != null && telem?.lon != null;
  // Show the marker at the current fix, or fall back to the last known good position.
  const pos       = hasFix ? [telem.lat, telem.lon] : (lastGoodPos ?? null);
  const stale     = pos != null && !hasFix;   // rendering last-known, not a live fix
  const gsPos     = gsLocation ? [gsLocation.lat, gsLocation.lon] : null;

  const stateColor = {
    PAD:      '#3fb950',
    LAUNCHED: '#f0883e',
    LANDED:   '#58a6ff',
  }[telem?.stateName] ?? '#8b949e';

  return (
    <MapContainer
      center={DEFAULT_CENTER}
      zoom={DEFAULT_ZOOM}
      style={{ height: '100%', width: '100%' }}
      zoomControl={true}
    >
      {/* Satellite base */}
      <TileLayer
        url="https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}"
        attribution='&copy; <a href="https://www.esri.com/">Esri</a> &mdash; Source: Esri, i-cubed, USDA, USGS, AEX, GeoEye, Getmapping, Aerogrid, IGN, IGP, UPR-EGP, and the GIS User Community'
        maxZoom={19}
      />
      {/* Labels overlay */}
      <TileLayer
        url="https://server.arcgisonline.com/ArcGIS/rest/services/Reference/World_Boundaries_and_Places/MapServer/tile/{z}/{y}/{x}"
        maxZoom={19}
        opacity={0.8}
      />

      {/* Range line: GS → rocket */}
      {gsPos && pos && (
        <Polyline
          positions={[gsPos, pos]}
          pathOptions={{ color: '#d29922', weight: 1.5, opacity: 0.7, dashArray: '6 5' }}
        />
      )}

      {/* Ground station marker */}
      {gsPos && (
        <>
          <CircleMarker
            center={gsPos}
            radius={10}
            pathOptions={{ color: '#d29922', weight: 2, fillOpacity: 0.15, fillColor: '#d29922' }}
          />
          <CircleMarker
            center={gsPos}
            radius={3}
            pathOptions={{ color: '#d29922', weight: 0, fillOpacity: 1, fillColor: '#d29922' }}
          />
        </>
      )}

      {/* Position trail */}
      {trail.length > 1 && (
        <Polyline
          positions={trail}
          pathOptions={{ color: stateColor, weight: 2, opacity: 0.7 }}
        />
      )}

      {/* Current position (or last-known when fix is lost) */}
      {pos && (
        <>
          {/* Outer ring — dashed and grey when stale */}
          <CircleMarker
            center={pos}
            radius={14}
            pathOptions={stale
              ? { color: '#8b949e', weight: 1.5, fillOpacity: 0.07, fillColor: '#8b949e', dashArray: '4 4' }
              : { color: stateColor, weight: 2,   fillOpacity: 0.12, fillColor: stateColor }
            }
          />
          {/* Inner dot */}
          <CircleMarker
            center={pos}
            radius={5}
            pathOptions={stale
              ? { color: '#8b949e', weight: 0, fillOpacity: 0.5, fillColor: '#8b949e' }
              : { color: stateColor, weight: 0, fillOpacity: 1,   fillColor: stateColor }
            }
          />
        </>
      )}

      {/* Only fly to position when we have a live fix, not stale last-known */}
      <FlyController center={hasFix ? pos : null} />
    </MapContainer>
  );
}
