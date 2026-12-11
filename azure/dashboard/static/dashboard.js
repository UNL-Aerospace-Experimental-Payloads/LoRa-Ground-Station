const hoursSelect = document.getElementById("hours-select");
const sessionSelect = document.getElementById("session-select");
const liveToggle = document.getElementById("live-toggle");
const exportButton = document.getElementById("export-button");
const statusText = document.getElementById("connection-status");
const statusDot = document.getElementById("connection-dot");
const notice = document.getElementById("notice");
let selectedSession = new URLSearchParams(window.location.search).get("session_id");
let lastRecords = [];
let loading = false;
let flightMap = null;
let flightTrackLayer = null;
let openStreetMapTiles = null;
let lastMapSession = null;
let mapHadPoints = false;

function initializeMap() {
  const mapElement = document.getElementById("flight-map");
  if (!window.L) {
    document.getElementById("map-empty").textContent =
      "Map library unavailable. Check your internet connection and reload.";
    return;
  }

  flightMap = L.map(mapElement, { scrollWheelZoom: true }).setView([39.5, -98.35], 4);
  openStreetMapTiles = L.tileLayer(
    "https://tile.openstreetmap.org/{z}/{x}/{y}.png",
    {
      maxZoom: 19,
      attribution:
        '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap contributors</a>',
    },
  );
  flightTrackLayer = L.layerGroup().addTo(flightMap);
}

function displayNumber(value, decimals = 1) {
  if (typeof value !== "number" || !Number.isFinite(value)) return "—";
  return value.toLocaleString(undefined, { maximumFractionDigits: decimals });
}

function displayTime(value) {
  if (!value) return "—";
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? "—" : date.toLocaleString();
}

function updateSessions(sessions, selected) {
  const oldValue = selectedSession;
  sessionSelect.replaceChildren();
  for (const session of sessions) {
    const option = document.createElement("option");
    option.value = session.session_id;
    option.textContent = `Session ${session.session_id} · ${session.record_count} records · ${displayTime(session.latest_seen)}`;
    sessionSelect.append(option);
  }
  if (sessions.length === 0) {
    const option = document.createElement("option");
    option.value = "";
    option.textContent = "No sessions in this window";
    sessionSelect.append(option);
    selectedSession = null;
  } else {
    const available = sessions.some((session) => session.session_id === selected);
    selectedSession = available ? selected : sessions[0].session_id;
    sessionSelect.value = selectedSession;
  }
  sessionSelect.disabled = sessions.length === 0;
  if (selectedSession !== oldValue) {
    updateExportLink();
  }
}

function updateExportLink() {
  if (!selectedSession) {
    exportButton.classList.add("disabled");
    exportButton.setAttribute("aria-disabled", "true");
    exportButton.removeAttribute("href");
    return;
  }
  const query = new URLSearchParams({
    session_id: selectedSession,
    hours: hoursSelect.value,
  });
  exportButton.href = `/api/export.csv?${query}`;
  exportButton.classList.remove("disabled");
  exportButton.setAttribute("aria-disabled", "false");
}

function setStatus(message, connected) {
  statusText.textContent = message;
  statusDot.classList.toggle("connected", connected);
  statusDot.classList.toggle("disconnected", !connected);
}

function setMetric(id, value, decimals) {
  document.getElementById(id).textContent = displayNumber(value, decimals);
}

function renderMetrics(records) {
  const latest = [...records].reverse().find((record) => record.packet_kind === "telemetry")
    || [...records].reverse().find((record) => record.altitude_m !== null);
  setMetric("metric-altitude", latest?.altitude_m, 1);
  setMetric("metric-temperature", latest?.temperature_c, 1);
  setMetric("metric-pressure", latest?.pressure_hpa, 1);
  document.getElementById("metric-packets").textContent = records.length.toLocaleString();
  const position = [...records].reverse().find(
    (record) => record.latitude !== null && record.longitude !== null,
  );
  document.getElementById("metric-position").textContent = position
    ? `${displayNumber(position.latitude, 5)}, ${displayNumber(position.longitude, 5)}`
    : "—";
}

function drawLineChart(canvasId, records, property, color, unit) {
  const canvas = document.getElementById(canvasId);
  const bounds = canvas.getBoundingClientRect();
  const width = Math.max(1, bounds.width);
  const height = Math.max(1, bounds.height);
  const ratio = window.devicePixelRatio || 1;
  canvas.width = Math.round(width * ratio);
  canvas.height = Math.round(height * ratio);
  const context = canvas.getContext("2d");
  context.scale(ratio, ratio);
  context.clearRect(0, 0, width, height);

  const points = records
    .map((record) => ({
      time: Date.parse(record.timestamp || record.enqueued_at || ""),
      value: record[property],
    }))
    .filter((point) => Number.isFinite(point.time) && Number.isFinite(point.value));
  const left = 46;
  const right = width - 12;
  const top = 14;
  const bottom = height - 32;
  context.font = "11px system-ui, sans-serif";
  context.fillStyle = "#81909d";
  context.strokeStyle = "#283541";
  context.lineWidth = 1;

  if (points.length === 0) {
    context.textAlign = "center";
    context.fillText("No data for this session", width / 2, height / 2);
    return;
  }

  const values = points.map((point) => point.value);
  let minimum = Math.min(...values);
  let maximum = Math.max(...values);
  if (minimum === maximum) {
    const padding = Math.abs(minimum) * 0.05 || 1;
    minimum -= padding;
    maximum += padding;
  }
  const start = points[0].time;
  const end = points[points.length - 1].time;
  const x = (time) => left + (end === start ? 0.5 : (time - start) / (end - start)) * (right - left);
  const y = (value) => bottom - ((value - minimum) / (maximum - minimum)) * (bottom - top);

  for (let index = 0; index <= 3; index += 1) {
    const gridY = top + ((bottom - top) * index) / 3;
    const value = maximum - ((maximum - minimum) * index) / 3;
    context.beginPath();
    context.moveTo(left, gridY);
    context.lineTo(right, gridY);
    context.stroke();
    context.textAlign = "right";
    context.fillText(`${value.toFixed(1)} ${unit}`, left - 8, gridY + 4);
  }

  context.strokeStyle = color;
  context.lineWidth = 2;
  context.lineJoin = "round";
  context.beginPath();
  points.forEach((point, index) => {
    const pointX = x(point.time);
    const pointY = y(point.value);
    if (index === 0) context.moveTo(pointX, pointY);
    else context.lineTo(pointX, pointY);
  });
  context.stroke();

  context.fillStyle = "#81909d";
  context.textAlign = "left";
  context.fillText(new Date(start).toLocaleTimeString(), left, height - 8);
  context.textAlign = "right";
  context.fillText(new Date(end).toLocaleTimeString(), right, height - 8);
}

function createTrackPopup(record) {
  const popup = document.createElement("div");
  const title = document.createElement("strong");
  title.textContent = `${record.packet_kind} · seq ${record.sequence ?? "—"}`;
  popup.append(title);
  const details = [
    `Time: ${displayTime(record.timestamp || record.enqueued_at)}`,
    `Position: ${record.latitude.toFixed(6)}, ${record.longitude.toFixed(6)}`,
    `Altitude: ${displayNumber(record.altitude_m, 1)} m`,
  ];
  for (const detail of details) {
    const line = document.createElement("div");
    line.textContent = detail;
    popup.append(line);
  }
  return popup;
}

function drawTrack(records, sessionId) {
  const emptyMessage = document.getElementById("map-empty");
  const countLabel = document.getElementById("map-point-count");
  const points = records.filter(
    (record) =>
      Number.isFinite(record.latitude) &&
      Number.isFinite(record.longitude) &&
      record.latitude >= -90 &&
      record.latitude <= 90 &&
      record.longitude >= -180 &&
      record.longitude <= 180,
  );

  countLabel.textContent = `${points.length.toLocaleString()} GPS fix${points.length === 1 ? "" : "es"}`;
  if (!flightMap || !flightTrackLayer || !openStreetMapTiles) {
    return;
  }

  flightTrackLayer.clearLayers();
  if (points.length === 0) {
    emptyMessage.textContent = "No GPS fixes for this session and time window.";
    emptyMessage.hidden = false;
    if (flightMap.hasLayer(openStreetMapTiles)) {
      flightMap.removeLayer(openStreetMapTiles);
    }
    lastMapSession = sessionId;
    mapHadPoints = false;
    return;
  }
  emptyMessage.hidden = true;
  if (!flightMap.hasLayer(openStreetMapTiles)) {
    openStreetMapTiles.addTo(flightMap);
  }

  const latLngs = points.map((point) => [point.latitude, point.longitude]);
  const route = L.polyline(latLngs, {
    color: "#1688a5",
    weight: 4,
    opacity: 0.9,
  }).addTo(flightTrackLayer);

  const markerLimit = 200;
  const markerStride = Math.max(1, Math.ceil(points.length / markerLimit));
  for (let index = 0; index < points.length; index += markerStride) {
    const point = points[index];
    L.circleMarker([point.latitude, point.longitude], {
      radius: index === 0 ? 6 : 4,
      color: index === 0 ? "#176b46" : "#126b83",
      fillColor: index === 0 ? "#66c596" : "#55b7d1",
      fillOpacity: 0.95,
      weight: 2,
    })
      .bindPopup(createTrackPopup(point))
      .addTo(flightTrackLayer);
  }

  const lastPoint = points[points.length - 1];
  if ((points.length - 1) % markerStride !== 0) {
    L.circleMarker([lastPoint.latitude, lastPoint.longitude], {
      radius: 7,
      color: "#8a6216",
      fillColor: "#f4b942",
      fillOpacity: 1,
      weight: 2,
    })
      .bindPopup(createTrackPopup(lastPoint))
      .addTo(flightTrackLayer);
  }
  route.bindPopup(createTrackPopup(lastPoint));

  const shouldFit = sessionId !== lastMapSession || !mapHadPoints;
  if (shouldFit) {
    if (points.length === 1) {
      flightMap.setView(latLngs[0], 14);
    } else {
      flightMap.fitBounds(route.getBounds(), { padding: [28, 28], maxZoom: 14 });
    }
  }
  lastMapSession = sessionId;
  mapHadPoints = true;
}

function renderRecords(records) {
  const body = document.getElementById("records-body");
  body.replaceChildren();
  document.getElementById("record-count").textContent =
    `${records.length.toLocaleString()} record${records.length === 1 ? "" : "s"}`;
  const recent = [...records].reverse().slice(0, 50);
  if (recent.length === 0) {
    const row = body.insertRow();
    const cell = row.insertCell();
    cell.colSpan = 7;
    cell.className = "empty-row";
    cell.textContent = "No telemetry records in this session and time window.";
  } else {
    for (const record of recent) {
      const row = body.insertRow();
      const values = [
        record.timestamp || record.enqueued_at,
        record.packet_kind,
        record.sequence,
        displayNumber(record.altitude_m, 1),
        displayNumber(record.temperature_c, 1),
        record.latitude !== null && record.longitude !== null
          ? `${displayNumber(record.latitude, 5)}, ${displayNumber(record.longitude, 5)}`
          : "—",
        displayNumber(record.rssi, 1),
      ];
      for (const value of values) {
        row.insertCell().textContent =
          value === null || value === undefined ? "—" : String(value);
      }
      row.cells[0].textContent = displayTime(values[0]);
    }
  }
  renderMetrics(records);
  drawLineChart("chart-altitude", records, "altitude_m", "#f4b942", "m");
  drawLineChart("chart-temperature", records, "temperature_c", "#ef786a", "°C");
  drawLineChart("chart-pressure", records, "pressure_hpa", "#55b7d1", "hPa");
  drawTrack(records, selectedSession);
}

async function loadTelemetry() {
  if (loading) return;
  loading = true;
  const query = new URLSearchParams({ hours: hoursSelect.value });
  if (selectedSession) query.set("session_id", selectedSession);
  try {
    const response = await fetch(`/api/telemetry?${query}`, { cache: "no-store" });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || "Telemetry request failed.");
    updateSessions(result.sessions, result.selected_session);
    selectedSession = result.selected_session;
    updateExportLink();
    lastRecords = result.records;
    renderRecords(lastRecords);

    const issues = [];
    if (result.truncated) issues.push("record limit reached; narrow the history window");
    if (result.malformed_records) {
      issues.push(`${result.malformed_records} malformed payload(s) used stored columns where available`);
    }
    notice.hidden = issues.length === 0;
    notice.textContent = issues.join(" · ");
    const refreshed = new Date().toLocaleTimeString();
    setStatus(
      issues.length ? `Updated ${refreshed} · ${issues.join(" · ")}` : `Updated ${refreshed}`,
      true,
    );
    if (result.records.length === 0 && result.sessions.length === 0) {
      statusText.textContent = `Connected · no HAB data in the last ${result.hours} hour(s)`;
    }
  } catch (error) {
    const message = error.message || "Telemetry connection failed.";
    setStatus(message, false);
    notice.hidden = false;
    notice.textContent = message;
    if (!sessionSelect.options.length || !sessionSelect.value) {
      const option = document.createElement("option");
      option.value = "";
      option.textContent = "Sessions unavailable";
      sessionSelect.replaceChildren(option);
    }
    sessionSelect.disabled = true;
  } finally {
    loading = false;
  }
}

document.getElementById("refresh-button").addEventListener("click", loadTelemetry);
hoursSelect.addEventListener("change", () => {
  selectedSession = null;
  updateExportLink();
  loadTelemetry();
});
sessionSelect.addEventListener("change", () => {
  selectedSession = sessionSelect.value || null;
  updateExportLink();
  loadTelemetry();
});
liveToggle.addEventListener("change", () => {
  if (liveToggle.checked) loadTelemetry();
});
window.addEventListener("resize", () => {
  renderRecords(lastRecords);
  if (flightMap) window.setTimeout(() => flightMap.invalidateSize(), 100);
});
window.setInterval(() => {
  if (liveToggle.checked) loadTelemetry();
}, 10_000);

updateExportLink();
initializeMap();
loadTelemetry();
