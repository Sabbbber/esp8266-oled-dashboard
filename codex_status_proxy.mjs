import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import tls from 'node:tls';

const LEVELDB_DIR = path.join(
  process.env.LOCALAPPDATA ?? '',
  'com.jlcodes.cockpit-tools',
  'EBWebView',
  'Default',
  'Local Storage',
  'leveldb'
);

const PORT = Number(process.env.CODEX_PROXY_PORT || 8099);
const LOG_PATH = path.join(process.cwd(), 'codex_status_proxy.log');
const BAMBU_CONFIG_PATH = path.join(process.env.APPDATA ?? '', 'BambuStudio', 'BambuStudio.conf');
const PRINTER_CACHE_MS = 2000;
const PRINTER_TIMEOUT_MS = 4500;
const VALID_EMAIL_PATTERN = /^[^\s@"\x00-\x1f\x7f]+@[^\s@"\x00-\x1f\x7f]+\.[^\s@"\x00-\x1f\x7f]+$/;

let printerSnapshot = null;
let printerLastFetchMs = 0;
let printerInFlight = null;

function logAccess(message) {
  fs.appendFileSync(LOG_PATH, `${new Date().toISOString()} ${message}\n`);
}

function formatLocalTimestamp(date = new Date()) {
  const pad = (value) => String(value).padStart(2, '0');
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
}

function parseFirstJsonObject(text) {
  try {
    return JSON.parse(text);
  } catch {
    // BambuStudio.conf can contain trailing bytes after the first JSON object.
  }

  const start = text.indexOf('{');
  if (start < 0) {
    throw new Error('Bambu Studio config does not contain JSON.');
  }

  let depth = 0;
  let inString = false;
  let escaped = false;
  for (let i = start; i < text.length; i++) {
    const ch = text[i];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (ch === '\\') {
        escaped = true;
      } else if (ch === '"') {
        inString = false;
      }
      continue;
    }
    if (ch === '"') {
      inString = true;
    } else if (ch === '{') {
      depth++;
    } else if (ch === '}') {
      depth--;
      if (depth === 0) {
        return JSON.parse(text.slice(start, i + 1));
      }
    }
  }

  throw new Error('Bambu Studio config JSON is incomplete.');
}

function readBambuStudioConfig() {
  if (!BAMBU_CONFIG_PATH || !fs.existsSync(BAMBU_CONFIG_PATH)) {
    return null;
  }
  return parseFirstJsonObject(fs.readFileSync(BAMBU_CONFIG_PATH, 'utf8'));
}

function addAccessEntriesFromValue(value, entries) {
  if (typeof value === 'string' && value.trim()) {
    entries.push({ accessCode: value.trim() });
    return;
  }
  if (!value || typeof value !== 'object') {
    return;
  }
  for (const [serial, entryValue] of Object.entries(value)) {
    if (typeof entryValue === 'string' && entryValue.trim()) {
      entries.push({ serial, accessCode: entryValue.trim() });
    } else if (entryValue && typeof entryValue === 'object') {
      const code = entryValue.access_code || entryValue.user_access_code || entryValue.code;
      if (typeof code === 'string' && code.trim()) {
        entries.push({ serial, accessCode: code.trim() });
      }
    }
  }
}

function collectAccessEntries(node, entries = []) {
  if (!node || typeof node !== 'object') {
    return entries;
  }

  for (const [key, value] of Object.entries(node)) {
    const lowerKey = key.toLowerCase();
    if (lowerKey === 'access_code' || lowerKey === 'user_access_code') {
      addAccessEntriesFromValue(value, entries);
    }
    if (value && typeof value === 'object') {
      collectAccessEntries(value, entries);
    }
  }

  return entries;
}

function getPrinterConfig() {
  const config = readBambuStudioConfig();
  const entries = config ? collectAccessEntries(config) : [];
  const envSerial = process.env.BAMBU_PRINTER_SERIAL?.trim();
  const envAccessCode = process.env.BAMBU_ACCESS_CODE?.trim();
  const matchingEntry =
    (envSerial && entries.find((entry) => entry.serial === envSerial)) ||
    entries.find((entry) => entry.serial && entry.accessCode) ||
    entries.find((entry) => entry.accessCode) ||
    null;

  const serial = envSerial || matchingEntry?.serial;
  const accessCode = envAccessCode || matchingEntry?.accessCode;
  const host = process.env.BAMBU_PRINTER_IP?.trim();
  if (!host || !serial || !accessCode) {
    throw new Error('BAMBU_PRINTER_IP or Bambu printer serial/access code is not configured.');
  }

  return {
    host,
    port: Number(process.env.BAMBU_PRINTER_PORT || 8883),
    serial,
    accessCode
  };
}

function encodeRemainingLength(value) {
  const bytes = [];
  do {
    let encoded = value % 128;
    value = Math.floor(value / 128);
    if (value > 0) {
      encoded |= 0x80;
    }
    bytes.push(encoded);
  } while (value > 0);
  return Buffer.from(bytes);
}

function encodeUtf8(text) {
  const body = Buffer.from(String(text), 'utf8');
  const length = Buffer.alloc(2);
  length.writeUInt16BE(body.length, 0);
  return Buffer.concat([length, body]);
}

function mqttPacket(header, ...parts) {
  const body = Buffer.concat(parts);
  return Buffer.concat([Buffer.from([header]), encodeRemainingLength(body.length), body]);
}

function mqttConnectPacket(clientId, username, password) {
  const variableHeader = Buffer.concat([
    encodeUtf8('MQTT'),
    Buffer.from([4, 0xc2, 0, 30])
  ]);
  return mqttPacket(0x10, variableHeader, encodeUtf8(clientId), encodeUtf8(username), encodeUtf8(password));
}

function mqttSubscribePacket(packetId, topic) {
  const id = Buffer.alloc(2);
  id.writeUInt16BE(packetId, 0);
  return mqttPacket(0x82, id, encodeUtf8(topic), Buffer.from([0]));
}

function mqttPublishPacket(topic, payload) {
  return mqttPacket(0x30, encodeUtf8(topic), Buffer.from(payload, 'utf8'));
}

class MqttPacketReader {
  constructor(socket) {
    this.socket = socket;
    this.buffer = Buffer.alloc(0);
    this.waiters = [];
    this.error = null;
    socket.on('data', (chunk) => {
      this.buffer = Buffer.concat([this.buffer, chunk]);
      this.pump();
    });
    socket.on('error', (err) => {
      this.error = err;
      this.pump();
    });
    socket.on('end', () => {
      this.error = new Error('MQTT socket closed.');
      this.pump();
    });
    socket.on('close', () => {
      this.error = this.error || new Error('MQTT socket closed.');
      this.pump();
    });
  }

  pump() {
    while (this.waiters.length > 0) {
      const waiter = this.waiters[0];
      if (this.buffer.length >= waiter.length) {
        this.waiters.shift();
        const chunk = this.buffer.subarray(0, waiter.length);
        this.buffer = this.buffer.subarray(waiter.length);
        waiter.resolve(chunk);
      } else if (this.error) {
        this.waiters.shift();
        waiter.reject(this.error);
      } else {
        break;
      }
    }
  }

  read(length) {
    if (this.buffer.length >= length) {
      const chunk = this.buffer.subarray(0, length);
      this.buffer = this.buffer.subarray(length);
      return Promise.resolve(chunk);
    }
    if (this.error) {
      return Promise.reject(this.error);
    }
    return new Promise((resolve, reject) => {
      this.waiters.push({ length, resolve, reject });
    });
  }

  async readPacket() {
    const first = (await this.read(1))[0];
    let multiplier = 1;
    let remainingLength = 0;
    let encodedByte = 0;
    for (let i = 0; i < 4; i++) {
      encodedByte = (await this.read(1))[0];
      remainingLength += (encodedByte & 127) * multiplier;
      if ((encodedByte & 128) === 0) {
        break;
      }
      multiplier *= 128;
    }
    if ((encodedByte & 128) !== 0) {
      throw new Error('Invalid MQTT remaining length.');
    }
    const body = remainingLength > 0 ? await this.read(remainingLength) : Buffer.alloc(0);
    return { type: first >> 4, flags: first & 0x0f, body };
  }
}

function parseMqttPublish(packet) {
  if (packet.type !== 3 || packet.body.length < 2) {
    return null;
  }
  const topicLength = packet.body.readUInt16BE(0);
  if (packet.body.length < 2 + topicLength) {
    return null;
  }
  const topic = packet.body.subarray(2, 2 + topicLength).toString('utf8');
  const payload = packet.body.subarray(2 + topicLength).toString('utf8');
  return { topic, payload };
}

function toNumber(value, fallback = 0) {
  const numeric = Number(value);
  return Number.isFinite(numeric) ? numeric : fallback;
}

function firstText(...values) {
  for (const value of values) {
    if (value === null || value === undefined) {
      continue;
    }
    const text = String(value).trim();
    if (text) {
      return text;
    }
  }
  return '';
}

function compactPrinterStatus(payload) {
  const parsed = JSON.parse(payload);
  const print = parsed.print || parsed.report || parsed;
  if (!print || typeof print !== 'object') {
    return null;
  }

  const hasStatus =
    Object.hasOwn(print, 'gcode_state') ||
    Object.hasOwn(print, 'mc_percent') ||
    Object.hasOwn(print, 'nozzle_temper') ||
    Object.hasOwn(print, 'bed_temper');
  if (!hasStatus) {
    return null;
  }

  return {
    state: 'OK',
    synced_at: formatLocalTimestamp(),
    printer: {
      name: 'A1',
      online: true,
      status: String(print.gcode_state || print.print_type || '--').toUpperCase(),
      progress: toNumber(print.mc_percent, 0),
      remain_min: toNumber(print.mc_remaining_time, 0),
      layer: toNumber(print.layer_num, 0),
      total_layer: toNumber(print.total_layer_num, 0),
      nozzle: toNumber(print.nozzle_temper, 0),
      nozzle_target: toNumber(print.nozzle_target_temper, 0),
      bed: toNumber(print.bed_temper, 0),
      bed_target: toNumber(print.bed_target_temper, 0),
      wifi: String(print.wifi_signal || '--'),
      error: toNumber(print.print_error, 0),
      fan: toNumber(print.cooling_fan_speed || print.fan_speed, 0),
      nozzle_diameter: firstText(print.nozzle_diameter, print.nozzle_size),
      nozzle_type: firstText(print.nozzle_type, print.nozzle_material),
      file: firstText(print.gcode_file, print.subtask_name, print.task_name, print.project_name)
    }
  };
}

async function fetchPrinterViaMqtt() {
  const config = getPrinterConfig();
  const socket = tls.connect({
    host: config.host,
    port: config.port,
    servername: config.host,
    rejectUnauthorized: false
  });
  const reader = new MqttPacketReader(socket);
  const clientId = `codex-proxy-${process.pid}-${Date.now() % 100000}`;
  const reportTopic = `device/${config.serial}/report`;
  const requestTopic = `device/${config.serial}/request`;

  try {
    await new Promise((resolve, reject) => {
      socket.once('secureConnect', resolve);
      socket.once('error', reject);
    });

    socket.write(mqttConnectPacket(clientId, 'bblp', config.accessCode));
    const connAck = await reader.readPacket();
    if (connAck.type !== 2 || connAck.body.length < 2 || connAck.body[1] !== 0) {
      throw new Error(`Bambu MQTT authentication failed (${connAck.body[1] ?? 'unknown'}).`);
    }

    socket.write(mqttSubscribePacket(1, reportTopic));
    while (true) {
      const packet = await reader.readPacket();
      if (packet.type === 9) {
        break;
      }
    }

    socket.write(mqttPublishPacket(requestTopic, JSON.stringify({ pushing: { sequence_id: '0', command: 'pushall' } })));
    while (true) {
      const packet = await reader.readPacket();
      const published = parseMqttPublish(packet);
      if (!published || published.topic !== reportTopic) {
        continue;
      }
      const snapshot = compactPrinterStatus(published.payload);
      if (snapshot) {
        return snapshot;
      }
    }
  } finally {
    socket.destroy();
  }
}

function offlinePrinterSnapshot() {
  return {
    state: 'PRINTER_OFFLINE',
    synced_at: formatLocalTimestamp(),
    printer: {
      name: 'A1',
      online: false
    }
  };
}

async function fetchPrinterSnapshot() {
  try {
    return await Promise.race([
      fetchPrinterViaMqtt(),
      new Promise((_, reject) => {
        setTimeout(() => reject(new Error('Bambu MQTT timeout.')), PRINTER_TIMEOUT_MS);
      })
    ]);
  } catch (err) {
    logAccess(`GET /printer fetch -> offline ${String(err?.message || err)}`);
    return offlinePrinterSnapshot();
  }
}

async function pickPrinterSnapshot() {
  const now = Date.now();
  if (printerSnapshot && now - printerLastFetchMs < PRINTER_CACHE_MS) {
    return printerSnapshot;
  }
  if (!printerInFlight) {
    printerInFlight = fetchPrinterSnapshot()
      .then((snapshot) => {
        printerSnapshot = snapshot;
        printerLastFetchMs = Date.now();
        return snapshot;
      })
      .finally(() => {
        printerInFlight = null;
      });
  }
  return printerInFlight;
}

function readLatestLevelDbText() {
  const files = fs
    .readdirSync(LEVELDB_DIR)
    .filter((name) => name.endsWith('.ldb') || name.endsWith('.log'))
    .map((name) => {
      const fullPath = path.join(LEVELDB_DIR, name);
      return { fullPath, stat: fs.statSync(fullPath) };
    })
    .sort((a, b) => b.stat.mtimeMs - a.stat.mtimeMs);

  return files.map((entry) => fs.readFileSync(entry.fullPath, 'latin1'));
}

function extractTextAfterMarker(texts, marker, minimumAccounts = 1, windowSize = 50000) {
  let fallback = null;
  for (const text of texts) {
    let markerIndex = text.lastIndexOf(marker);
    while (markerIndex >= 0) {
      const block = text.slice(markerIndex, markerIndex + windowSize);
      fallback ??= block;
      const emails = new Set(
        [...block.matchAll(/"email":"([^"]+)"/g)]
          .map((match) => match[1])
          .filter((email) => VALID_EMAIL_PATTERN.test(email))
      );
      if (emails.size >= minimumAccounts) {
        return block;
      }
      if (markerIndex === 0) {
        break;
      }
      markerIndex = text.lastIndexOf(marker, markerIndex - 1);
    }
  }
  return fallback;
}

function pickSnapshot() {
  const texts = readLatestLevelDbText();
  const currentBlock = extractTextAfterMarker(texts, 'agtools.codex.accounts.current');
  const cacheBlock = extractTextAfterMarker(texts, 'agtools.codex.accounts.cache', 2);
  const sourceText = [currentBlock, cacheBlock].filter(Boolean).join('\n');

  if (!sourceText) {
    throw new Error('No Codex account snapshot found in local storage.');
  }

  const emailRegex = /"email":"([^"]+)"/g;
  const seen = new Set();
  const accounts = [];
  for (const match of sourceText.matchAll(emailRegex)) {
    const email = match[1];
    if (!VALID_EMAIL_PATTERN.test(email)) {
      continue;
    }
    if (seen.has(email)) continue;
    seen.add(email);
    const start = match.index || 0;
    const block = sourceText.slice(start, start + 7000);
    const grab = (re, fallback = null) => {
      const m = block.match(re);
      return m ? m[1] : fallback;
    };

    const plan = grab(/"plan_type":"([^"]+)"/);
    const hourlyPercentage = grab(/"hourly_percentage":(\d+)/);
    const weeklyPercentage = grab(/"weekly_percentage":(\d+)/);
    const hourlyReset = grab(/"hourly_reset_time":(\d+)/);
    const weeklyReset = grab(/"weekly_reset_time":(\d+)/);
    const usageUpdatedAt = grab(/"usage_updated_at":(\d+)/);
    const tokenUpdatedAt = grab(/"token_updated_at":(\d+)/);
    const lastUsed = grab(/"last_used":(\d+)/);
    const createdAt = grab(/"created_at":(\d+)/);
    const resetCredits = grab(/"reset_credits_available":(\d+)/);

    const accountTime = Number(usageUpdatedAt || tokenUpdatedAt || lastUsed || createdAt || 0);
    const hourlyResetSeconds = Number(hourlyReset || 0);
    const weeklyResetSeconds = Number(weeklyReset || 0);
    const nowSeconds = Date.now() / 1000;

    accounts.push({
      email,
      plan: String(plan || '--').toUpperCase(),
      hourly: `${hourlyPercentage || '--'}%`,
      weekly: `${weeklyPercentage || '--'}%`,
      reset: `${Math.max(0, Math.round(hourlyResetSeconds - nowSeconds))}s`,
      weekly_reset: `${Math.max(0, Math.round(weeklyResetSeconds - nowSeconds))}s`,
      credits: resetCredits || '--',
      updated_at: accountTime
        ? new Date(accountTime * 1000).toISOString().replace('T', ' ').slice(0, 19)
        : '--',
      details: {
        hourly_percentage: hourlyPercentage ? Number(hourlyPercentage) : null,
        weekly_percentage: weeklyPercentage ? Number(weeklyPercentage) : null,
        hourly_reset_time: hourlyReset ? Number(hourlyReset) : null,
        weekly_reset_time: weeklyResetSeconds || null,
        reset_credits_available: resetCredits ? Number(resetCredits) : null
      }
    });
    if (accounts.length >= 2) break;
  }

  const primary = accounts[0];
  const secondary = accounts[1] || null;

  if (!primary) {
    throw new Error('No Codex account snapshot found in local storage.');
  }

  return {
    state: 'OK',
    synced_at: formatLocalTimestamp(),
    email: primary.email,
    plan: primary.plan,
    hourly: primary.hourly,
    weekly: primary.weekly,
    reset: primary.reset,
    updated_at: primary.updated_at,
    accounts,
    details: primary.details
  };
}

const server = http.createServer(async (req, res) => {
  const pathname = (req.url || '').split('?')[0];

  if (pathname === '/codex') {
    try {
      const snapshot = pickSnapshot();
      logAccess(`GET /codex from ${req.socket.remoteAddress || 'unknown'} -> 200`);
      res.writeHead(200, { 'content-type': 'application/json; charset=utf-8', 'access-control-allow-origin': '*' });
      res.end(JSON.stringify(snapshot));
    } catch (err) {
      logAccess(`GET /codex from ${req.socket.remoteAddress || 'unknown'} -> 500 ${String(err?.message || err)}`);
      res.writeHead(500, { 'content-type': 'application/json; charset=utf-8', 'access-control-allow-origin': '*' });
      res.end(JSON.stringify({ error: String(err?.message || err) }));
    }
    return;
  }

  if (pathname === '/printer') {
    const remoteAddress = req.socket.remoteAddress || 'unknown';
    const snapshot = await pickPrinterSnapshot();
    logAccess(`GET /printer from ${remoteAddress} -> 200 ${snapshot.state}`);
    res.writeHead(200, { 'content-type': 'application/json; charset=utf-8', 'access-control-allow-origin': '*' });
    res.end(JSON.stringify(snapshot));
    return;
  }

  {
    res.writeHead(404, { 'content-type': 'application/json; charset=utf-8' });
    res.end(JSON.stringify({ error: 'not_found' }));
    return;
  }
});

server.listen(PORT, '0.0.0.0', () => {
  console.log(`codex-status-proxy listening on http://0.0.0.0:${PORT}/codex and /printer`);
});
