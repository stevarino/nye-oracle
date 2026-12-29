#include "web_server.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "codec_utils.hpp"
#include "esp_log.h"
#include "log_buffer.hpp"
#include "sdkconfig.h"

namespace oracle {

namespace {

constexpr const char* kTag = "web_srv";

bool json_extract_int(const std::string& json, const char* key, int& out_val) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ':')) {
        ++pos;
    }
    if (pos >= json.size()) return false;
    char* end = nullptr;
    long v = std::strtol(json.c_str() + pos, &end, 10);
    if (end == json.c_str() + pos) return false;
    out_val = static_cast<int>(v);
    return true;
}

bool json_extract_bool(const std::string& json, const char* key, bool& out_val) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ':')) {
        ++pos;
    }
    if (json.compare(pos, 4, "true") == 0) {
        out_val = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out_val = false;
        return true;
    }
    return false;
}

constexpr const char kIndexHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>NYE Oracle — Console</title>
<style>
  :root {
    --bg: #0d1117;
    --panel: #161b22;
    --border: #30363d;
    --text: #e6edf3;
    --muted: #8b949e;
    --green: #3fb950;
    --blue: #58a6ff;
    --purple: #bc8cff;
    --amber: #d29922;
    --red: #f85149;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    font-family: ui-sans-serif, system-ui, -apple-system, sans-serif;
    background: var(--bg);
    color: var(--text);
    display: flex;
    flex-direction: column;
    height: 100vh;
  }
  nav {
    background: #010409;
    border-bottom: 1px solid var(--border);
    padding: 8px 16px;
    display: flex;
    align-items: center;
    gap: 16px;
    flex-wrap: wrap;
  }
  nav .brand { font-weight: 700; font-size: 0.98rem; letter-spacing: 0.02em; margin-right: 4px; }
  nav a {
    color: var(--muted);
    text-decoration: none;
    font-size: 0.86rem;
    padding: 4px 10px;
    border-radius: 6px;
  }
  nav a:hover { color: var(--text); background: #21262d; }
  nav a.current { color: var(--text); background: #21262d; border: 1px solid var(--border); font-weight: 600; }
  .char-quick {
    margin-left: auto;
    display: flex;
    align-items: center;
    gap: 8px;
    font-size: 0.82rem;
    color: var(--muted);
  }
  .batt-widget {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    padding: 3px 9px;
    border-radius: 999px;
    background: #161b22;
    border: 1px solid var(--border);
    font-size: 0.78rem;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    color: var(--text);
  }
  .batt-icon {
    position: relative;
    width: 24px;
    height: 12px;
    border: 1.5px solid var(--muted);
    border-radius: 2.5px;
    padding: 1.5px;
    display: flex;
    align-items: center;
  }
  .batt-icon::after {
    content: "";
    position: absolute;
    right: -4px;
    top: 2.5px;
    width: 2.5px;
    height: 5px;
    background: var(--muted);
    border-radius: 0 1px 1px 0;
  }
  .batt-fill {
    height: 100%;
    width: 0%;
    border-radius: 1px;
    background: var(--green);
    transition: width 0.3s ease;
  }
  .batt-widget.mid .batt-fill { background: var(--amber); }
  .batt-widget.low .batt-fill { background: var(--red); }
  .batt-widget.low { border-color: var(--red); color: var(--red); }
  header {
    background: var(--panel);
    border-bottom: 1px solid var(--border);
    padding: 10px 16px;
    display: flex;
    flex-wrap: wrap;
    gap: 10px;
    align-items: center;
    justify-content: space-between;
  }
  .title-group { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
  .badge {
    font-size: 0.74rem;
    font-weight: 600;
    padding: 3px 9px;
    border-radius: 999px;
    text-transform: uppercase;
    background: #21262d;
    border: 1px solid var(--border);
    color: var(--muted);
  }
  .badge.recording  { background: rgba(63,185,80,0.18); border-color: var(--green); color: var(--green); }
  .badge.thinking   { background: rgba(188,140,255,0.18); border-color: var(--purple); color: var(--purple); }
  .badge.playing    { background: rgba(88,166,255,0.18); border-color: var(--blue); color: var(--blue); }
  .badge.connecting { background: rgba(210,153,34,0.18); border-color: var(--amber); color: var(--amber); }
  .badge.low        { background: rgba(248,81,73,0.18); border-color: var(--red); color: var(--red); }
  .badge.idle       { background: rgba(139,148,158,0.12); color: var(--text); }
  .stats {
    font-size: 0.8rem;
    color: var(--muted);
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
  }
  .controls { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; }
  button, select {
    background: #21262d;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 5px 10px;
    font-size: 0.8rem;
    cursor: pointer;
  }
  button:hover { background: #30363d; }
  button.active { border-color: var(--blue); color: var(--blue); }
  button.primary { background: #238636; border-color: #2ea043; color: #fff; font-weight: 600; }
  button.primary:hover { background: #2ea043; }

  #settings-panel {
    background: var(--panel);
    border-bottom: 1px solid var(--border);
    padding: 12px 16px;
    display: none;
  }
  #settings-panel.open { display: block; }
  .grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(210px, 1fr));
    gap: 10px;
    margin-bottom: 10px;
  }
  label {
    display: flex;
    flex-direction: column;
    gap: 4px;
    font-size: 0.78rem;
    color: var(--muted);
  }
  label.inline {
    flex-direction: row;
    align-items: center;
    gap: 8px;
    color: var(--text);
    padding-top: 18px;
  }
  input[type="text"], input[type="password"], input[type="number"] {
    background: #0d1117;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 6px 8px;
    font-size: 0.84rem;
    font-family: inherit;
  }
  .save-row { display: flex; align-items: center; gap: 10px; margin-top: 4px; }
  #save-msg { font-size: 0.8rem; color: var(--green); }

  main {
    flex: 1;
    overflow: hidden;
    display: flex;
    flex-direction: column;
    padding: 10px 16px;
  }
  #log-box {
    flex: 1;
    margin: 0;
    padding: 12px;
    background: #010409;
    border: 1px solid var(--border);
    border-radius: 8px;
    overflow-y: auto;
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    font-size: 0.82rem;
    line-height: 1.45;
    white-space: pre-wrap;
    word-break: break-word;
  }
  .log-e { color: var(--red); }
  .log-w { color: var(--amber); }
  .log-i { color: var(--green); }
  .log-d { color: var(--muted); }
</style>
</head>
<body>
<nav>
  <span class="brand">NYE Oracle</span>
  <a href="/" class="current">Console</a>
  <a href="/characters">Character Manager</a>
  <a href="/wifi">WiFi Manager</a>
  <div class="char-quick">
    <span>Active:</span>
    <select id="quick-char" title="Switch active character"></select>
    <div id="batt-widget" class="batt-widget" title="1S2P Battery Level">
      <div class="batt-icon"><div id="batt-fill" class="batt-fill"></div></div>
      <span id="batt-text">--%</span>
    </div>
  </div>
</nav>
<header>
  <div class="title-group">
    <span id="state-badge" class="badge idle">connecting</span>
    <span id="gemini-badge" class="badge">gemini: --</span>
    <span id="ts-badge" class="badge" style="display:none;">ts: --</span>
  </div>
  <div class="stats" id="stats">Waiting for status...</div>
  <div class="controls">
    <audio id="rec-player" controls style="height:28px;max-width:210px;"></audio>
    <button id="btn-settings">Device &amp; API Settings</button>
    <button id="btn-reset">Reset Session</button>
    <button id="btn-tone">Test Tone</button>
    <button id="btn-autoscroll" class="active">Auto-scroll: ON</button>
    <button id="btn-pause">Pause</button>
    <button id="btn-clear">Clear</button>
  </div>
</header>

<section id="settings-panel">
  <div class="grid">
    <label>
      Gemini API Key (leave blank to keep existing)
      <input id="cfg-key" type="password" placeholder="AIza..." autocomplete="off">
    </label>
    <label>
      Gemini Live Model
      <input id="cfg-model" type="text" placeholder="gemini-live-1">
    </label>
    <label>
      Speaker Volume (%)
      <input id="cfg-vol" type="number" min="0" max="100" value="50">
    </label>
    <label>
      Mic Gain Shift (16=0dB, 14=+12dB, 12=+24dB, 10=+36dB)
      <input id="cfg-shift" type="number" min="8" max="16" value="12">
    </label>
    <label class="inline">
      <input id="cfg-loopback" type="checkbox">
      Local loopback only (skip Gemini)
    </label>
  </div>
  <div class="save-row">
    <button id="btn-save" class="primary">Save &amp; Reconnect Gemini</button>
    <span id="save-msg"></span>
  </div>
</section>

<main>
  <div id="ts-login-banner" style="display:none;margin-bottom:8px;padding:8px 12px;border-radius:8px;background:rgba(210,153,34,0.16);border:1px solid var(--amber);font-size:0.84rem;">
    Tailscale login required: <a id="ts-login-link" href="#" target="_blank" style="color:var(--blue);word-break:break-all;"></a>
  </div>
  <div id="log-box"></div>
</main>
<script>
  const logBox = document.getElementById('log-box');
  const stateBadge = document.getElementById('state-badge');
  const geminiBadge = document.getElementById('gemini-badge');
  const tsBadge = document.getElementById('ts-badge');
  const tsBanner = document.getElementById('ts-login-banner');
  const tsLink = document.getElementById('ts-login-link');
  const battWidget = document.getElementById('batt-widget');
  const battFill = document.getElementById('batt-fill');
  const battText = document.getElementById('batt-text');
  const statsEl = document.getElementById('stats');
  const recPlayer = document.getElementById('rec-player');
  const quickChar = document.getElementById('quick-char');
  const settingsPanel = document.getElementById('settings-panel');
  const btnSettings = document.getElementById('btn-settings');
  const btnReset = document.getElementById('btn-reset');
  const btnTone = document.getElementById('btn-tone');
  const btnAuto = document.getElementById('btn-autoscroll');
  const btnPause = document.getElementById('btn-pause');
  const btnClear = document.getElementById('btn-clear');
  const btnSave = document.getElementById('btn-save');
  const saveMsg = document.getElementById('save-msg');

  let offset = 0;
  let paused = false;
  let autoScroll = true;
  let partialLine = '';
  let lastRecCount = 0;
  const maxLines = 1500;

  btnSettings.onclick = () => {
    const open = settingsPanel.classList.toggle('open');
    btnSettings.classList.toggle('active', open);
    if (open) loadConfig();
  };
  btnReset.onclick = async () => {
    try { await fetch('/api/session/reset', { method: 'POST' }); } catch (_) {}
  };
  btnTone.onclick = async () => {
    try { await fetch('/api/test-tone', { method: 'POST' }); } catch (_) {}
  };
  btnAuto.onclick = () => {
    autoScroll = !autoScroll;
    btnAuto.textContent = 'Auto-scroll: ' + (autoScroll ? 'ON' : 'OFF');
    btnAuto.classList.toggle('active', autoScroll);
  };
  btnPause.onclick = () => {
    paused = !paused;
    btnPause.textContent = paused ? 'Resume' : 'Pause';
    btnPause.classList.toggle('active', paused);
  };
  btnClear.onclick = async () => {
    logBox.textContent = '';
    partialLine = '';
    try { await fetch('/api/logs/clear', { method: 'POST' }); } catch (_) {}
  };

  async function loadQuickCharacters() {
    try {
      const res = await fetch('/api/characters', { cache: 'no-store' });
      if (!res.ok) return;
      const data = await res.json();
      quickChar.innerHTML = '';
      for (const ch of data.characters) {
        const opt = document.createElement('option');
        opt.value = ch.id;
        opt.textContent = `${ch.name} (${ch.voice})`;
        if (ch.id === data.active_id) opt.selected = true;
        quickChar.appendChild(opt);
      }
    } catch (_) {}
  }

  quickChar.onchange = async () => {
    const id = quickChar.value;
    if (!id) return;
    try {
      await fetch('/api/characters/activate', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id })
      });
    } catch (_) {}
  };

  async function loadConfig() {
    try {
      const res = await fetch('/api/config', { cache: 'no-store' });
      if (!res.ok) return;
      const c = await res.json();
      document.getElementById('cfg-key').value = '';
      document.getElementById('cfg-key').placeholder = c.has_api_key ? '(key configured - enter new to replace)' : 'AIza... (not set)';
      document.getElementById('cfg-model').value = c.model || 'gemini-live-1';
      document.getElementById('cfg-vol').value = c.speaker_volume_pct;
      document.getElementById('cfg-shift').value = c.mic_gain_shift;
      document.getElementById('cfg-loopback').checked = !!c.loopback_only;
    } catch (_) {}
  }

  btnSave.onclick = async () => {
    saveMsg.textContent = 'Saving...';
    const payload = {
      api_key: document.getElementById('cfg-key').value.trim(),
      model: document.getElementById('cfg-model').value.trim(),
      speaker_volume_pct: Number(document.getElementById('cfg-vol').value),
      mic_gain_shift: Number(document.getElementById('cfg-shift').value),
      loopback_only: document.getElementById('cfg-loopback').checked
    };
    try {
      const res = await fetch('/api/config', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload)
      });
      saveMsg.textContent = res.ok ? 'Saved! Reconnecting session...' : 'Save failed';
      if (res.ok) {
        document.getElementById('cfg-key').value = '';
        setTimeout(() => { saveMsg.textContent = ''; }, 3000);
      }
    } catch (_) {
      saveMsg.textContent = 'Network error';
    }
  };

  function appendLogText(text) {
    if (!text) return;
    const combined = partialLine + text;
    const lines = combined.split('\n');
    partialLine = lines.pop();

    const frag = document.createDocumentFragment();
    for (const line of lines) {
      const div = document.createElement('div');
      if (line.startsWith('E (')) div.className = 'log-e';
      else if (line.startsWith('W (')) div.className = 'log-w';
      else if (line.startsWith('I (')) div.className = 'log-i';
      else if (line.startsWith('D (') || line.startsWith('V (')) div.className = 'log-d';
      div.textContent = line;
      frag.appendChild(div);
    }
    logBox.appendChild(frag);
    while (logBox.childNodes.length > maxLines) {
      logBox.removeChild(logBox.firstChild);
    }
    if (autoScroll) {
      logBox.scrollTop = logBox.scrollHeight;
    }
  }

  async function pollLogs() {
    if (!paused) {
      try {
        const res = await fetch('/api/logs?since=' + offset, { cache: 'no-store' });
        if (res.ok) {
          const next = res.headers.get('X-Log-Offset');
          if (next !== null) offset = Number(next) || offset;
          const text = await res.text();
          appendLogText(text);
        }
      } catch (_) {}
    }
    setTimeout(pollLogs, 500);
  }

  async function pollStatus() {
    try {
      const res = await fetch('/api/status', { cache: 'no-store' });
      if (res.ok) {
        const s = await res.json();
        stateBadge.textContent = s.state;
        stateBadge.className = 'badge ' + s.state;
        if (s.loopback) {
          geminiBadge.textContent = 'mode: loopback';
          geminiBadge.className = 'badge';
        } else if (s.gemini_connected) {
          geminiBadge.textContent = 'gemini: live';
          geminiBadge.className = 'badge recording';
        } else {
          geminiBadge.textContent = 'gemini: standby';
          geminiBadge.className = 'badge connecting';
        }
        if (s.ts_enabled) {
          tsBadge.style.display = 'inline-block';
          if (s.ts_connected && s.ts_vpn_ip) {
            tsBadge.textContent = 'ts: ' + s.ts_vpn_ip;
            tsBadge.className = 'badge recording';
          } else {
            tsBadge.textContent = 'ts: ' + (s.ts_state || 'connecting');
            tsBadge.className = 'badge connecting';
          }
        } else {
          tsBadge.style.display = 'none';
        }
        if (s.ts_auth_url) {
          tsBanner.style.display = 'block';
          tsLink.href = s.ts_auth_url;
          tsLink.textContent = s.ts_auth_url;
        } else {
          tsBanner.style.display = 'none';
        }
        if (s.battery_pct >= 0) {
          const volts = (s.battery_mv / 1000).toFixed(2);
          battFill.style.width = Math.max(0, Math.min(100, s.battery_pct)) + '%';
          battText.textContent = `${s.battery_pct}% (${volts}V)`;
          battWidget.className = 'batt-widget' + (s.battery_pct <= 15 ? ' low' : s.battery_pct <= 35 ? ' mid' : '');
        } else {
          battFill.style.width = '0%';
          battText.textContent = `${(s.battery_mv / 1000).toFixed(2)}V`;
          battWidget.className = 'batt-widget';
        }
        if (s.active_char_id && quickChar.value !== s.active_char_id) {
          quickChar.value = s.active_char_id;
        }
        const heapKb = Math.round(s.free_heap / 1024);
        const psramKb = Math.round(s.free_psram / 1024);
        statsEl.textContent =
          `WiFi: ${s.wifi_ssid || 'n/a'} (${s.wifi_detail || 'n/a'}, ${s.ip || 'n/a'}) | Up: ${s.uptime_sec}s | Turns: ${s.recordings} ` +
          `(last ${s.last_rec_ms}ms, peak ${s.last_peak}) | Heap: ${heapKb}KB | PSRAM: ${psramKb}KB`;
        if (s.recordings > lastRecCount && s.state === 'idle') {
          lastRecCount = s.recordings;
          recPlayer.src = '/api/recording.wav?t=' + Date.now();
        }
      }
    } catch (_) {
      stateBadge.textContent = 'offline';
      stateBadge.className = 'badge';
    }
    setTimeout(pollStatus, 1000);
  }

  loadQuickCharacters();
  pollLogs();
  pollStatus();
</script>
</body>
</html>
)HTML";

constexpr const char kCharactersHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>NYE Oracle — Character Manager</title>
<style>
  :root {
    --bg: #0d1117;
    --panel: #161b22;
    --card: #0d1117;
    --border: #30363d;
    --text: #e6edf3;
    --muted: #8b949e;
    --green: #3fb950;
    --blue: #58a6ff;
    --red: #f85149;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    font-family: ui-sans-serif, system-ui, -apple-system, sans-serif;
    background: var(--bg);
    color: var(--text);
    min-height: 100vh;
    display: flex;
    flex-direction: column;
  }
  nav {
    background: #010409;
    border-bottom: 1px solid var(--border);
    padding: 8px 16px;
    display: flex;
    align-items: center;
    gap: 16px;
  }
  nav .brand { font-weight: 700; font-size: 0.98rem; letter-spacing: 0.02em; margin-right: 4px; }
  nav a {
    color: var(--muted);
    text-decoration: none;
    font-size: 0.86rem;
    padding: 4px 10px;
    border-radius: 6px;
  }
  nav a:hover { color: var(--text); background: #21262d; }
  nav a.current { color: var(--text); background: #21262d; border: 1px solid var(--border); font-weight: 600; }
  .batt-widget {
    margin-left: auto;
    display: inline-flex;
    align-items: center;
    gap: 6px;
    padding: 3px 9px;
    border-radius: 999px;
    background: #161b22;
    border: 1px solid var(--border);
    font-size: 0.78rem;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    color: var(--text);
  }
  .batt-icon {
    position: relative;
    width: 24px;
    height: 12px;
    border: 1.5px solid var(--muted);
    border-radius: 2.5px;
    padding: 1.5px;
    display: flex;
    align-items: center;
  }
  .batt-icon::after {
    content: "";
    position: absolute;
    right: -4px;
    top: 2.5px;
    width: 2.5px;
    height: 5px;
    background: var(--muted);
    border-radius: 0 1px 1px 0;
  }
  .batt-fill { height: 100%; width: 0%; border-radius: 1px; background: var(--green); transition: width 0.3s ease; }
  .batt-widget.mid .batt-fill { background: #d29922; }
  .batt-widget.low .batt-fill { background: var(--red); }
  .batt-widget.low { border-color: var(--red); color: var(--red); }

  .layout {
    flex: 1;
    display: grid;
    grid-template-columns: 320px 1fr;
    gap: 16px;
    padding: 16px;
    max-width: 1200px;
    width: 100%;
    margin: 0 auto;
  }
  @media (max-width: 780px) {
    .layout { grid-template-columns: 1fr; }
  }
  .panel {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 10px;
    padding: 14px;
    display: flex;
    flex-direction: column;
    gap: 12px;
  }
  .panel-header {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
  }
  h2 { margin: 0; font-size: 1rem; }
  .char-list {
    display: flex;
    flex-direction: column;
    gap: 8px;
  }
  .char-card {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 10px 12px;
    cursor: pointer;
    transition: border-color 0.12s;
  }
  .char-card:hover { border-color: #484f58; }
  .char-card.selected { border-color: var(--blue); }
  .char-card.is-active { border-left: 3px solid var(--green); }
  .card-top {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 6px;
    margin-bottom: 4px;
  }
  .char-name { font-weight: 600; font-size: 0.92rem; }
  .pill {
    font-size: 0.7rem;
    padding: 2px 7px;
    border-radius: 999px;
    border: 1px solid var(--border);
    color: var(--muted);
    background: #161b22;
  }
  .pill.active {
    background: rgba(63,185,80,0.18);
    border-color: var(--green);
    color: var(--green);
    font-weight: 600;
  }
  .card-preview {
    font-size: 0.78rem;
    color: var(--muted);
    display: -webkit-box;
    -webkit-line-clamp: 2;
    -webkit-box-orient: vertical;
    overflow: hidden;
    margin-bottom: 8px;
  }
  .card-actions { display: flex; gap: 6px; }
  label {
    display: flex;
    flex-direction: column;
    gap: 5px;
    font-size: 0.82rem;
    color: var(--muted);
  }
  .row-2 {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 12px;
  }
  @media (max-width: 560px) {
    .row-2 { grid-template-columns: 1fr; }
  }
  input[type="text"], textarea {
    background: #0d1117;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 8px 10px;
    font-size: 0.88rem;
    font-family: inherit;
    width: 100%;
  }
  textarea { resize: vertical; line-height: 1.45; }
  #f-context { min-height: 150px; }
  #f-notes { min-height: 110px; }
  button {
    background: #21262d;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 6px 12px;
    font-size: 0.82rem;
    cursor: pointer;
  }
  button:hover { background: #30363d; }
  button.primary { background: #238636; border-color: #2ea043; color: #fff; font-weight: 600; }
  button.primary:hover { background: #2ea043; }
  button.accent { background: #1f6feb; border-color: #388bfd; color: #fff; font-weight: 600; }
  button.accent:hover { background: #388bfd; }
  button.danger { color: var(--red); border-color: rgba(248,81,73,0.4); }
  button.danger:hover { background: rgba(248,81,73,0.15); }
  button.sm { padding: 3px 8px; font-size: 0.76rem; }
  .form-actions {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 8px;
    margin-top: 4px;
  }
  #toast { font-size: 0.84rem; color: var(--green); }
  #toast.err { color: var(--red); }
</style>
</head>
<body>
<nav>
  <span class="brand">NYE Oracle</span>
  <a href="/">Console</a>
  <a href="/characters" class="current">Character Manager</a>
  <a href="/wifi">WiFi Manager</a>
  <div id="batt-widget" class="batt-widget" title="1S2P Battery Level">
    <div class="batt-icon"><div id="batt-fill" class="batt-fill"></div></div>
    <span id="batt-text">--%</span>
  </div>
</nav>

<div class="layout">
  <section class="panel">
    <div class="panel-header">
      <h2>Saved Characters</h2>
      <button id="btn-new" class="sm">+ New</button>
    </div>
    <div id="char-list" class="char-list">Loading...</div>
  </section>

  <section class="panel">
    <div class="panel-header">
      <h2 id="editor-title">Edit Character</h2>
      <span id="editor-badge" class="pill"></span>
    </div>

    <div class="row-2">
      <label>
        Name
        <input id="f-name" type="text" placeholder="e.g. NYE Oracle, Cosmic Fortune Teller, Pirate Captain">
      </label>
      <label>
        Voice (pick preset or type any Gemini voice)
        <input id="f-voice" type="text" list="voice-list" placeholder="Charon">
        <datalist id="voice-list">
          <option value="Fola">Fola (Default)</option>
          <option value="Charon">Charon (Deep / Informative)</option>
          <option value="Puck">Puck (Upbeat)</option>
          <option value="Kore">Kore (Firm)</option>
          <option value="Fenrir">Fenrir (Excitable)</option>
          <option value="Aoede">Aoede (Breezy)</option>
          <option value="Zephyr">Zephyr (Bright)</option>
          <option value="Leda">Leda (Youthful)</option>
          <option value="Orus">Orus (Warm / Firm)</option>
        </datalist>
      </label>
    </div>

    <label>
      Context (character backstory, personality, party setting, rules)
      <textarea id="f-context" placeholder="Who is this character? What do they know? How should they answer questions?"></textarea>
    </label>

    <label>
      Voice Notes (tone, cadence, accent, pacing, spoken length)
      <textarea id="f-notes" placeholder="e.g. Speak with dramatic pauses, warm wit, and keep answers to 2-3 punchy sentences."></textarea>
    </label>

    <div class="form-actions">
      <button id="btn-save-load" class="primary">Save &amp; Load Character</button>
      <button id="btn-save" class="accent">Save Only</button>
      <button id="btn-delete" class="danger" style="margin-left:auto;display:none;">Delete</button>
    </div>
    <div id="toast"></div>
  </section>
</div>

<script>
  const listEl = document.getElementById('char-list');
  const editorTitle = document.getElementById('editor-title');
  const editorBadge = document.getElementById('editor-badge');
  const fName = document.getElementById('f-name');
  const fVoice = document.getElementById('f-voice');
  const fContext = document.getElementById('f-context');
  const fNotes = document.getElementById('f-notes');
  const btnNew = document.getElementById('btn-new');
  const btnSaveLoad = document.getElementById('btn-save-load');
  const btnSave = document.getElementById('btn-save');
  const btnDelete = document.getElementById('btn-delete');
  const toastEl = document.getElementById('toast');

  let characters = [];
  let activeId = '';
  let editingId = '';

  function showToast(msg, isErr = false) {
    toastEl.textContent = msg;
    toastEl.className = isErr ? 'err' : '';
    if (msg) {
      setTimeout(() => { if (toastEl.textContent === msg) toastEl.textContent = ''; }, 3500);
    }
  }

  function loadIntoEditor(ch) {
    if (!ch) {
      editingId = '';
      editorTitle.textContent = 'New Character';
      editorBadge.textContent = 'unsaved';
      editorBadge.className = 'pill';
      fName.value = '';
      fVoice.value = 'Fola';
      fContext.value = '';
      fNotes.value = '';
      btnDelete.style.display = 'none';
    } else {
      editingId = ch.id;
      editorTitle.textContent = 'Edit Character';
      const isAct = (ch.id === activeId);
      editorBadge.textContent = isAct ? 'ACTIVE' : 'saved';
      editorBadge.className = isAct ? 'pill active' : 'pill';
      fName.value = ch.name || '';
      fVoice.value = ch.voice || 'Fola';
      fContext.value = ch.context || '';
      fNotes.value = ch.voice_notes || '';
      btnDelete.style.display = 'inline-block';
    }
    renderList();
  }

  function renderList() {
    listEl.innerHTML = '';
    if (!characters.length) {
      listEl.textContent = 'No characters saved yet. Click "+ New" to create one.';
      return;
    }
    for (const ch of characters) {
      const card = document.createElement('div');
      card.className = 'char-card' +
        (ch.id === editingId ? ' selected' : '') +
        (ch.id === activeId ? ' is-active' : '');
      card.onclick = () => loadIntoEditor(ch);

      const top = document.createElement('div');
      top.className = 'card-top';

      const nameSpan = document.createElement('span');
      nameSpan.className = 'char-name';
      nameSpan.textContent = ch.name;
      top.appendChild(nameSpan);

      const pills = document.createElement('div');
      pills.style.display = 'flex';
      pills.style.gap = '4px';

      const vPill = document.createElement('span');
      vPill.className = 'pill';
      vPill.textContent = ch.voice;
      pills.appendChild(vPill);

      if (ch.id === activeId) {
        const aPill = document.createElement('span');
        aPill.className = 'pill active';
        aPill.textContent = 'ACTIVE';
        pills.appendChild(aPill);
      }
      top.appendChild(pills);
      card.appendChild(top);

      const prev = document.createElement('div');
      prev.className = 'card-preview';
      prev.textContent = ch.context || ch.voice_notes || '(no context yet)';
      card.appendChild(prev);

      const actions = document.createElement('div');
      actions.className = 'card-actions';

      if (ch.id !== activeId) {
        const bLoad = document.createElement('button');
        bLoad.className = 'sm primary';
        bLoad.textContent = 'Load';
        bLoad.onclick = (e) => { e.stopPropagation(); activateCharacter(ch.id, ch.name); };
        actions.appendChild(bLoad);
      }

      const bEdit = document.createElement('button');
      bEdit.className = 'sm';
      bEdit.textContent = 'Edit';
      bEdit.onclick = (e) => { e.stopPropagation(); loadIntoEditor(ch); };
      actions.appendChild(bEdit);

      card.appendChild(actions);
      listEl.appendChild(card);
    }
  }

  async function refresh(selectId = null) {
    try {
      const res = await fetch('/api/characters', { cache: 'no-store' });
      if (!res.ok) return;
      const data = await res.json();
      characters = data.characters || [];
      activeId = data.active_id || '';
      const targetId = selectId || editingId || activeId;
      const found = characters.find(c => c.id === targetId) || characters[0] || null;
      loadIntoEditor(found);
    } catch (_) {
      showToast('Failed to load characters', true);
    }
  }

  async function saveCharacter(activate) {
    const name = fName.value.trim();
    if (!name) {
      showToast('Character name is required', true);
      fName.focus();
      return;
    }
    const payload = {
      id: editingId,
      name,
      voice: fVoice.value.trim() || 'Fola',
      context: fContext.value,
      voice_notes: fNotes.value,
      activate: !!activate
    };
    try {
      const res = await fetch('/api/characters', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload)
      });
      if (!res.ok) {
        showToast('Failed to save character', true);
        return;
      }
      const data = await res.json();
      await refresh(data.id);
      showToast(activate
        ? `Saved & loaded "${name}" — Gemini reconnecting...`
        : `Saved "${name}"`);
    } catch (_) {
      showToast('Network error while saving', true);
    }
  }

  async function activateCharacter(id, name) {
    try {
      const res = await fetch('/api/characters/activate', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id })
      });
      if (!res.ok) {
        showToast('Failed to load character', true);
        return;
      }
      await refresh(id);
      showToast(`Loaded "${name}" — Gemini reconnecting...`);
    } catch (_) {
      showToast('Network error', true);
    }
  }

  async function deleteCharacter() {
    if (!editingId) return;
    const ch = characters.find(c => c.id === editingId);
    if (!confirm(`Delete character "${ch ? ch.name : editingId}"?`)) return;
    try {
      const res = await fetch('/api/characters/delete', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id: editingId })
      });
      if (!res.ok) {
        showToast('Failed to delete character', true);
        return;
      }
      editingId = '';
      await refresh();
      showToast('Character deleted');
    } catch (_) {
      showToast('Network error', true);
    }
  }

  btnNew.onclick = () => { loadIntoEditor(null); fName.focus(); };
  btnSaveLoad.onclick = () => saveCharacter(true);
  btnSave.onclick = () => saveCharacter(false);
  btnDelete.onclick = () => deleteCharacter();

  async function pollBattery() {
    try {
      const res = await fetch('/api/status', { cache: 'no-store' });
      if (!res.ok) return;
      const s = await res.json();
      const w = document.getElementById('batt-widget');
      const f = document.getElementById('batt-fill');
      const t = document.getElementById('batt-text');
      if (s.battery_pct >= 0) {
        f.style.width = Math.max(0, Math.min(100, s.battery_pct)) + '%';
        t.textContent = `${s.battery_pct}% (${(s.battery_mv / 1000).toFixed(2)}V)`;
        w.className = 'batt-widget' + (s.battery_pct <= 15 ? ' low' : s.battery_pct <= 35 ? ' mid' : '');
      } else {
        f.style.width = '0%';
        t.textContent = `${(s.battery_mv / 1000).toFixed(2)}V`;
        w.className = 'batt-widget';
      }
    } catch (_) {}
  }

  refresh();
  pollBattery();
  setInterval(pollBattery, 4000);
</script>
</body>
</html>
)HTML";

constexpr const char kWifiHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>NYE Oracle — WiFi Manager</title>
<style>
  :root {
    --bg: #0d1117;
    --panel: #161b22;
    --card: #0d1117;
    --border: #30363d;
    --text: #e6edf3;
    --muted: #8b949e;
    --green: #3fb950;
    --blue: #58a6ff;
    --amber: #d29922;
    --red: #f85149;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    font-family: ui-sans-serif, system-ui, -apple-system, sans-serif;
    background: var(--bg);
    color: var(--text);
    min-height: 100vh;
    display: flex;
    flex-direction: column;
  }
  nav {
    background: #010409;
    border-bottom: 1px solid var(--border);
    padding: 8px 16px;
    display: flex;
    align-items: center;
    gap: 16px;
    flex-wrap: wrap;
  }
  nav .brand { font-weight: 700; font-size: 0.98rem; letter-spacing: 0.02em; margin-right: 4px; }
  nav a {
    color: var(--muted);
    text-decoration: none;
    font-size: 0.86rem;
    padding: 4px 10px;
    border-radius: 6px;
  }
  nav a:hover { color: var(--text); background: #21262d; }
  nav a.current { color: var(--text); background: #21262d; border: 1px solid var(--border); font-weight: 600; }
  .batt-widget {
    margin-left: auto;
    display: inline-flex;
    align-items: center;
    gap: 6px;
    padding: 3px 9px;
    border-radius: 999px;
    background: #161b22;
    border: 1px solid var(--border);
    font-size: 0.78rem;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    color: var(--text);
  }
  .batt-icon {
    position: relative;
    width: 24px;
    height: 12px;
    border: 1.5px solid var(--muted);
    border-radius: 2.5px;
    padding: 1.5px;
    display: flex;
    align-items: center;
  }
  .batt-icon::after {
    content: "";
    position: absolute;
    right: -4px;
    top: 2.5px;
    width: 2.5px;
    height: 5px;
    background: var(--muted);
    border-radius: 0 1px 1px 0;
  }
  .batt-fill { height: 100%; width: 0%; border-radius: 1px; background: var(--green); transition: width 0.3s ease; }
  .batt-widget.mid .batt-fill { background: var(--amber); }
  .batt-widget.low .batt-fill { background: var(--red); }
  .batt-widget.low { border-color: var(--red); color: var(--red); }

  .wrap {
    max-width: 1050px;
    width: 100%;
    margin: 0 auto;
    padding: 16px;
    display: flex;
    flex-direction: column;
    gap: 16px;
  }
  .status-bar {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 10px;
    padding: 12px 16px;
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
  }
  .status-info { display: flex; flex-wrap: wrap; align-items: center; gap: 10px; font-size: 0.88rem; }
  .pill {
    font-size: 0.72rem;
    padding: 2px 8px;
    border-radius: 999px;
    border: 1px solid var(--border);
    color: var(--muted);
    background: #161b22;
  }
  .pill.ok { background: rgba(63,185,80,0.18); border-color: var(--green); color: var(--green); font-weight: 600; }
  .pill.warn { background: rgba(210,153,34,0.18); border-color: var(--amber); color: var(--amber); font-weight: 600; }
  .pill.open { border-color: var(--blue); color: var(--blue); }

  .grid {
    display: grid;
    grid-template-columns: 1.2fr 1fr;
    gap: 16px;
  }
  @media (max-width: 780px) { .grid { grid-template-columns: 1fr; } }

  .panel {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 10px;
    padding: 14px;
    display: flex;
    flex-direction: column;
    gap: 12px;
  }
  .panel-header { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
  h2 { margin: 0; font-size: 1rem; }
  .hint { font-size: 0.78rem; color: var(--muted); margin: 0; }

  .net-list, .scan-list { display: flex; flex-direction: column; gap: 8px; }
  .net-row {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 10px 12px;
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    flex-wrap: wrap;
  }
  .net-row.connected { border-left: 3px solid var(--green); }
  .net-left { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
  .prio { font-family: ui-monospace, Menlo, monospace; font-size: 0.8rem; color: var(--muted); min-width: 24px; }
  .ssid { font-weight: 600; font-size: 0.92rem; }
  .net-actions { display: flex; gap: 5px; }

  .scan-item {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 7px 10px;
    display: flex;
    align-items: center;
    justify-content: space-between;
    cursor: pointer;
    font-size: 0.84rem;
  }
  .scan-item:hover { border-color: var(--blue); }

  label { display: flex; flex-direction: column; gap: 5px; font-size: 0.82rem; color: var(--muted); }
  label.inline { flex-direction: row; align-items: center; gap: 8px; color: var(--text); }
  input[type="text"], input[type="password"] {
    background: #0d1117;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 8px 10px;
    font-size: 0.88rem;
    font-family: inherit;
    width: 100%;
  }
  button {
    background: #21262d;
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 6px 11px;
    font-size: 0.8rem;
    cursor: pointer;
  }
  button:hover { background: #30363d; }
  button:disabled { opacity: 0.4; cursor: default; }
  button.primary { background: #238636; border-color: #2ea043; color: #fff; font-weight: 600; }
  button.primary:hover { background: #2ea043; }
  button.danger { color: var(--red); border-color: rgba(248,81,73,0.4); }
  button.danger:hover { background: rgba(248,81,73,0.15); }
  button.sm { padding: 3px 8px; font-size: 0.75rem; }
  .btn-row { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
  #toast { font-size: 0.84rem; color: var(--green); }
  #toast.err { color: var(--red); }
</style>
</head>
<body>
<nav>
  <span class="brand">NYE Oracle</span>
  <a href="/">Console</a>
  <a href="/characters">Character Manager</a>
  <a href="/wifi" class="current">WiFi Manager</a>
  <div id="batt-widget" class="batt-widget" title="1S2P Battery Level">
    <div class="batt-icon"><div id="batt-fill" class="batt-fill"></div></div>
    <span id="batt-text">--%</span>
  </div>
</nav>

<div class="wrap">
  <section class="status-bar">
    <div class="status-info">
      <strong>Current Connection:</strong>
      <span id="cur-ssid">--</span>
      <span id="cur-detail" class="pill">--</span>
      <span id="cur-ip" class="pill">--</span>
    </div>
    <button id="btn-reconnect" class="primary">Reconnect (Try Priority Order)</button>
  </section>

  <section class="panel">
    <div class="panel-header">
      <h2>Tailscale VPN (MicroLink)</h2>
      <div style="display:flex;gap:6px;align-items:center;flex-wrap:wrap;">
        <span id="ts-state-pill" class="pill">disabled</span>
        <span id="ts-ip-pill" class="pill" style="display:none;"></span>
        <span id="ts-peers-pill" class="pill" style="display:none;"></span>
      </div>
    </div>
    <p class="hint">
      Reach this device from anywhere on your Tailnet at <code>http://&lt;100.x.y.z&gt;/</code>.
      Leave Auth Key blank to authorize via a one-click Tailscale login link (saved in flash once approved).
    </p>
    <div id="ts-auth-box" style="display:none;padding:8px 10px;border-radius:6px;background:rgba(210,153,34,0.16);border:1px solid var(--amber);font-size:0.84rem;">
      Approve this device in Tailscale: <a id="ts-auth-link" href="#" target="_blank" style="color:var(--blue);word-break:break-all;"></a>
    </div>
    <div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:10px;align-items:end;">
      <label class="inline" style="padding-bottom:6px;">
        <input id="ts-enable" type="checkbox">
        Enable Tailscale
      </label>
      <label>
        Tailscale Hostname
        <input id="ts-host" type="text" maxlength="32" placeholder="nye-oracle">
      </label>
      <label>
        Auth Key (optional: tskey-auth-...)
        <input id="ts-key" type="password" placeholder="(optional — blank uses login URL)" autocomplete="off">
      </label>
      <label id="wrap-ts-clear" class="inline" style="display:none;padding-bottom:6px;">
        <input id="ts-clear-key" type="checkbox">
        Clear saved auth key
      </label>
    </div>
    <div class="btn-row">
      <button id="btn-ts-save" class="primary">Save &amp; Apply Tailscale</button>
      <button id="btn-ts-reset" class="danger">Reset Tailscale Identity</button>
      <span id="ts-toast" style="font-size:0.84rem;color:var(--green);"></span>
    </div>
  </section>

  <div class="grid">
    <section class="panel">
      <div class="panel-header">
        <h2>Saved Networks (Priority Order)</h2>
      </div>
      <p class="hint">
        Networks are tried top-to-bottom. Captive portals are automatically detected and agreed to when possible;
        if upstream internet fails, the device falls through to the next network.
      </p>
      <div id="net-list" class="net-list">Loading...</div>
    </section>

    <div style="display:flex;flex-direction:column;gap:16px;">
      <section class="panel">
        <div class="panel-header">
          <h2 id="form-title">Add WiFi Network</h2>
          <button id="btn-clear-form" class="sm" style="display:none;">Cancel Edit</button>
        </div>
        <label>
          SSID (Network Name)
          <input id="f-ssid" type="text" maxlength="32" placeholder="e.g. Hotel_Guest or MyHotspot">
        </label>
        <label>
          Password (optional — leave blank for open WiFi)
          <input id="f-pass" type="password" maxlength="64" placeholder="(optional)" autocomplete="new-password">
        </label>
        <label id="wrap-clear-pass" class="inline" style="display:none;">
          <input id="f-clear-pass" type="checkbox">
          Clear password (switch to open network)
        </label>
        <div class="btn-row">
          <button id="btn-save" class="primary">Save Network</button>
          <span id="toast"></span>
        </div>
      </section>

      <section class="panel">
        <div class="panel-header">
          <h2>Nearby Networks</h2>
          <button id="btn-scan" class="sm">Scan WiFi</button>
        </div>
        <div id="scan-list" class="scan-list">
          <span class="hint">Click "Scan WiFi" to discover nearby SSIDs.</span>
        </div>
      </section>
    </div>
  </div>
</div>

<script>
  const curSsid = document.getElementById('cur-ssid');
  const curDetail = document.getElementById('cur-detail');
  const curIp = document.getElementById('cur-ip');
  const netList = document.getElementById('net-list');
  const scanList = document.getElementById('scan-list');
  const formTitle = document.getElementById('form-title');
  const fSsid = document.getElementById('f-ssid');
  const fPass = document.getElementById('f-pass');
  const wrapClearPass = document.getElementById('wrap-clear-pass');
  const fClearPass = document.getElementById('f-clear-pass');
  const btnClearForm = document.getElementById('btn-clear-form');
  const btnSave = document.getElementById('btn-save');
  const btnReconnect = document.getElementById('btn-reconnect');
  const btnScan = document.getElementById('btn-scan');
  const toastEl = document.getElementById('toast');

  let networks = [];
  let activeSsid = '';
  let editingId = '';

  function showToast(msg, isErr = false) {
    toastEl.textContent = msg;
    toastEl.className = isErr ? 'err' : '';
    if (msg) setTimeout(() => { if (toastEl.textContent === msg) toastEl.textContent = ''; }, 3500);
  }

  function resetForm() {
    editingId = '';
    formTitle.textContent = 'Add WiFi Network';
    fSsid.value = '';
    fPass.value = '';
    fPass.placeholder = '(optional — leave blank for open WiFi)';
    fClearPass.checked = false;
    wrapClearPass.style.display = 'none';
    btnClearForm.style.display = 'none';
  }

  function editNetwork(n) {
    editingId = n.id;
    formTitle.textContent = 'Edit WiFi Network';
    fSsid.value = n.ssid;
    fPass.value = '';
    fPass.placeholder = n.has_password ? '(unchanged — enter new to replace)' : '(open network — enter password to secure)';
    fClearPass.checked = false;
    wrapClearPass.style.display = n.has_password ? 'flex' : 'none';
    btnClearForm.style.display = 'inline-block';
    fSsid.focus();
  }

  function renderNetworks() {
    netList.innerHTML = '';
    if (!networks.length) {
      netList.innerHTML = '<span class="hint">No networks saved yet. Add one on the right.</span>';
      return;
    }
    networks.forEach((n, idx) => {
      const row = document.createElement('div');
      const isConn = activeSsid && n.ssid === activeSsid;
      row.className = 'net-row' + (isConn ? ' connected' : '');

      const left = document.createElement('div');
      left.className = 'net-left';

      const pr = document.createElement('span');
      pr.className = 'prio';
      pr.textContent = '#' + (idx + 1);
      left.appendChild(pr);

      const ss = document.createElement('span');
      ss.className = 'ssid';
      ss.textContent = n.ssid;
      left.appendChild(ss);

      const sec = document.createElement('span');
      sec.className = n.has_password ? 'pill' : 'pill open';
      sec.textContent = n.has_password ? 'Secured' : 'Open';
      left.appendChild(sec);

      if (isConn) {
        const cb = document.createElement('span');
        cb.className = 'pill ok';
        cb.textContent = 'CONNECTED';
        left.appendChild(cb);
      }

      const actions = document.createElement('div');
      actions.className = 'net-actions';

      const bUp = document.createElement('button');
      bUp.className = 'sm';
      bUp.textContent = '▲';
      bUp.title = 'Move up (higher priority)';
      bUp.disabled = (idx === 0);
      bUp.onclick = () => moveNet(n.id, -1);
      actions.appendChild(bUp);

      const bDn = document.createElement('button');
      bDn.className = 'sm';
      bDn.textContent = '▼';
      bDn.title = 'Move down (lower priority)';
      bDn.disabled = (idx === networks.length - 1);
      bDn.onclick = () => moveNet(n.id, 1);
      actions.appendChild(bDn);

      const bEd = document.createElement('button');
      bEd.className = 'sm';
      bEd.textContent = 'Edit';
      bEd.onclick = () => editNetwork(n);
      actions.appendChild(bEd);

      const bDel = document.createElement('button');
      bDel.className = 'sm danger';
      bDel.textContent = 'Delete';
      bDel.onclick = () => deleteNet(n);
      actions.appendChild(bDel);

      row.appendChild(left);
      row.appendChild(actions);
      netList.appendChild(row);
    });
  }

  async function refresh() {
    try {
      const res = await fetch('/api/wifi', { cache: 'no-store' });
      if (!res.ok) return;
      const data = await res.json();
      networks = data.networks || [];
      activeSsid = data.status ? (data.status.ssid || '') : '';
      curSsid.textContent = activeSsid || 'Not connected';
      curIp.textContent = data.status && data.status.ip ? ('IP: ' + data.status.ip) : 'No IP';
      const detail = data.status ? (data.status.detail || 'idle') : 'idle';
      curDetail.textContent = detail;
      curDetail.className = 'pill ' + (data.status && data.status.upstream_ok ? 'ok' : 'warn');
      renderNetworks();
    } catch (_) {}
  }

  async function moveNet(id, delta) {
    try {
      await fetch('/api/wifi/move', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id, delta })
      });
      await refresh();
    } catch (_) {}
  }

  async function deleteNet(n) {
    if (!confirm(`Remove WiFi network "${n.ssid}"?`)) return;
    try {
      await fetch('/api/wifi/delete', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id: n.id })
      });
      if (editingId === n.id) resetForm();
      await refresh();
      showToast(`Removed "${n.ssid}"`);
    } catch (_) {}
  }

  btnSave.onclick = async () => {
    const ssid = fSsid.value.trim();
    if (!ssid) {
      showToast('SSID is required', true);
      fSsid.focus();
      return;
    }
    try {
      const res = await fetch('/api/wifi', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          id: editingId,
          ssid,
          password: fPass.value,
          clear_password: fClearPass.checked
        })
      });
      if (!res.ok) {
        showToast('Failed to save WiFi network', true);
        return;
      }
      resetForm();
      await refresh();
      showToast(`Saved "${ssid}"`);
    } catch (_) {
      showToast('Network error', true);
    }
  };

  btnClearForm.onclick = resetForm;

  btnReconnect.onclick = async () => {
    showToast('Reconnecting using priority list (IP may change)...');
    try { await fetch('/api/wifi/reconnect', { method: 'POST' }); } catch (_) {}
  };

  btnScan.onclick = async () => {
    btnScan.disabled = true;
    scanList.innerHTML = '<span class="hint">Scanning nearby WiFi networks...</span>';
    try {
      const res = await fetch('/api/wifi/scan', { cache: 'no-store' });
      const aps = res.ok ? await res.json() : [];
      scanList.innerHTML = '';
      if (!aps.length) {
        scanList.innerHTML = '<span class="hint">No networks found.</span>';
      } else {
        for (const ap of aps) {
          const el = document.createElement('div');
          el.className = 'scan-item';
          el.onclick = () => {
            resetForm();
            fSsid.value = ap.ssid;
            if (!ap.open) fPass.focus();
            showToast(`Selected "${ap.ssid}"`);
          };
          const left = document.createElement('span');
          left.textContent = ap.ssid;
          const right = document.createElement('span');
          right.style.display = 'flex';
          right.style.gap = '6px';
          const badge = document.createElement('span');
          badge.className = ap.open ? 'pill open' : 'pill';
          badge.textContent = ap.open ? 'Open' : 'Secured';
          const sig = document.createElement('span');
          sig.className = 'pill';
          sig.textContent = ap.rssi + ' dBm';
          right.appendChild(badge);
          right.appendChild(sig);
          el.appendChild(left);
          el.appendChild(right);
          scanList.appendChild(el);
        }
      }
    } catch (_) {
      scanList.innerHTML = '<span class="hint">Scan failed.</span>';
    }
    btnScan.disabled = false;
  };

  async function pollBattery() {
    try {
      const res = await fetch('/api/status', { cache: 'no-store' });
      if (!res.ok) return;
      const s = await res.json();
      const w = document.getElementById('batt-widget');
      const f = document.getElementById('batt-fill');
      const t = document.getElementById('batt-text');
      if (s.battery_pct >= 0) {
        f.style.width = Math.max(0, Math.min(100, s.battery_pct)) + '%';
        t.textContent = `${s.battery_pct}% (${(s.battery_mv / 1000).toFixed(2)}V)`;
        w.className = 'batt-widget' + (s.battery_pct <= 15 ? ' low' : s.battery_pct <= 35 ? ' mid' : '');
      } else {
        f.style.width = '0%';
        t.textContent = `${(s.battery_mv / 1000).toFixed(2)}V`;
        w.className = 'batt-widget';
      }
    } catch (_) {}
  }

  async function pollTailscale(populateForm = false) {
    try {
      const res = await fetch('/api/tailscale', { cache: 'no-store' });
      if (!res.ok) return;
      const t = await res.json();
      const sp = document.getElementById('ts-state-pill');
      const ip = document.getElementById('ts-ip-pill');
      const pp = document.getElementById('ts-peers-pill');
      const box = document.getElementById('ts-auth-box');
      const lnk = document.getElementById('ts-auth-link');

      sp.textContent = t.state || 'disabled';
      sp.className = 'pill ' + (t.connected ? 'ok' : (t.enabled ? 'warn' : ''));
      if (t.vpn_ip) {
        ip.style.display = 'inline-block';
        ip.textContent = t.vpn_ip;
        ip.className = 'pill ok';
      } else {
        ip.style.display = 'none';
      }
      if (t.connected) {
        pp.style.display = 'inline-block';
        pp.textContent = t.peer_count + ' peer(s)';
      } else {
        pp.style.display = 'none';
      }
      if (t.auth_url) {
        box.style.display = 'block';
        lnk.href = t.auth_url;
        lnk.textContent = t.auth_url;
      } else {
        box.style.display = 'none';
      }
      if (populateForm) {
        document.getElementById('ts-enable').checked = !!t.enabled;
        document.getElementById('ts-host').value = t.hostname || 'nye-oracle';
        document.getElementById('ts-key').value = '';
        document.getElementById('ts-key').placeholder = t.has_auth_key
          ? '(key saved — enter new to replace)'
          : (t.has_stored_creds ? '(registered in NVS — no key needed)' : '(optional — blank uses login URL)');
        document.getElementById('wrap-ts-clear').style.display = t.has_auth_key ? 'flex' : 'none';
        document.getElementById('ts-clear-key').checked = false;
      }
    } catch (_) {}
  }

  document.getElementById('btn-ts-save').onclick = async () => {
    const msg = document.getElementById('ts-toast');
    msg.textContent = 'Applying...';
    msg.style.color = 'var(--green)';
    try {
      const res = await fetch('/api/tailscale', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          enabled: document.getElementById('ts-enable').checked,
          hostname: document.getElementById('ts-host').value.trim(),
          auth_key: document.getElementById('ts-key').value.trim(),
          clear_key: document.getElementById('ts-clear-key').checked
        })
      });
      msg.textContent = res.ok ? 'Saved! Updating Tailscale...' : 'Failed to save';
      if (!res.ok) msg.style.color = 'var(--red)';
      else setTimeout(() => pollTailscale(true), 1200);
    } catch (_) {
      msg.textContent = 'Network error';
      msg.style.color = 'var(--red)';
    }
  };

  document.getElementById('btn-ts-reset').onclick = async () => {
    if (!confirm('Erase stored Tailscale device keys from flash and re-register?')) return;
    const msg = document.getElementById('ts-toast');
    try {
      await fetch('/api/tailscale/reset', { method: 'POST' });
      msg.textContent = 'Identity reset! Re-registering if enabled...';
      setTimeout(() => pollTailscale(true), 1500);
    } catch (_) {}
  };

  refresh();
  pollBattery();
  pollTailscale(true);
  setInterval(() => { refresh(); pollBattery(); pollTailscale(false); }, 4000);
</script>
</body>
</html>
)HTML";

} // namespace

WebServer::~WebServer() {
    stop();
}

esp_err_t WebServer::start(Callbacks&& callbacks) {
    if (server_ != nullptr) {
        return ESP_OK;
    }
    cb_ = std::move(callbacks);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = CONFIG_ORACLE_HTTP_PORT;
    cfg.stack_size = 8192;
    cfg.max_open_sockets = 6;
    cfg.max_uri_handlers = 28;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&server_, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        {"/",                        HTTP_GET,  &WebServer::handle_index,              this},
        {"/characters",              HTTP_GET,  &WebServer::handle_characters_page,    this},
        {"/wifi",                    HTTP_GET,  &WebServer::handle_wifi_page,          this},
        {"/api/logs",                HTTP_GET,  &WebServer::handle_logs,               this},
        {"/api/logs/clear",          HTTP_POST, &WebServer::handle_logs_clear,         this},
        {"/api/status",              HTTP_GET,  &WebServer::handle_status,             this},
        {"/api/test-tone",           HTTP_POST, &WebServer::handle_test_tone,          this},
        {"/api/recording.wav",       HTTP_GET,  &WebServer::handle_recording_wav,      this},
        {"/api/config",              HTTP_GET,  &WebServer::handle_get_config,         this},
        {"/api/config",              HTTP_POST, &WebServer::handle_post_config,        this},
        {"/api/session/reset",       HTTP_POST, &WebServer::handle_reset_session,      this},
        {"/api/characters",          HTTP_GET,  &WebServer::handle_list_characters,    this},
        {"/api/characters",          HTTP_POST, &WebServer::handle_save_character,     this},
        {"/api/characters/activate", HTTP_POST, &WebServer::handle_activate_character, this},
        {"/api/characters/delete",   HTTP_POST, &WebServer::handle_delete_character,   this},
        {"/api/wifi",                HTTP_GET,  &WebServer::handle_list_wifi,          this},
        {"/api/wifi",                HTTP_POST, &WebServer::handle_save_wifi,          this},
        {"/api/wifi/move",           HTTP_POST, &WebServer::handle_move_wifi,          this},
        {"/api/wifi/delete",         HTTP_POST, &WebServer::handle_delete_wifi,        this},
        {"/api/wifi/reconnect",      HTTP_POST, &WebServer::handle_reconnect_wifi,     this},
        {"/api/wifi/scan",           HTTP_GET,  &WebServer::handle_scan_wifi,          this},
        {"/api/tailscale",           HTTP_GET,  &WebServer::handle_get_tailscale,      this},
        {"/api/tailscale",           HTTP_POST, &WebServer::handle_post_tailscale,     this},
        {"/api/tailscale/reset",     HTTP_POST, &WebServer::handle_reset_tailscale,    this},
    };
    for (const auto& u : uris) {
        httpd_register_uri_handler(server_, &u);
    }

    ESP_LOGI(kTag, "HTTP server listening on port %d", CONFIG_ORACLE_HTTP_PORT);
    return ESP_OK;
}

void WebServer::stop() {
    if (server_ != nullptr) {
        httpd_stop(server_);
        server_ = nullptr;
    }
}

esp_err_t WebServer::read_body(httpd_req_t* req, size_t max_bytes, std::string& out) {
    if (req->content_len <= 0 || static_cast<size_t>(req->content_len) > max_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    out.assign(static_cast<size_t>(req->content_len), '\0');
    size_t received = 0;
    while (received < out.size()) {
        int r = httpd_req_recv(req, out.data() + received, out.size() - received);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
            return ESP_FAIL;
        }
        received += static_cast<size_t>(r);
    }
    return ESP_OK;
}

esp_err_t WebServer::handle_index(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kIndexHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_characters_page(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kCharactersHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_wifi_page(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kWifiHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_logs(httpd_req_t* req) {
    uint64_t since = 0;
    char query[64];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[32];
        if (httpd_query_key_value(query, "since", val, sizeof(val)) == ESP_OK) {
            since = std::strtoull(val, nullptr, 10);
        }
    }

    std::string chunk;
    uint64_t next_offset = since;
    LogBuffer::instance().read_since(since, chunk, next_offset);

    char offset_hdr[32];
    std::snprintf(offset_hdr, sizeof(offset_hdr), "%llu",
                  static_cast<unsigned long long>(next_offset));

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Log-Offset", offset_hdr);
    return httpd_resp_send(req, chunk.data(), static_cast<ssize_t>(chunk.size()));
}

esp_err_t WebServer::handle_logs_clear(httpd_req_t* req) {
    LogBuffer::instance().clear();
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "cleared", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_status(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    DeviceStatus st{};
    if (self != nullptr && self->cb_.get_status) {
        st = self->cb_.get_status();
    }

    std::string json;
    json.reserve(448);
    json += "{\"state\":\"" + codec::json_escape(st.state) + "\",";
    json += "\"ip\":\"" + codec::json_escape(st.ip_address) + "\",";
    json += "\"wifi_ssid\":\"" + codec::json_escape(st.wifi_ssid) + "\",";
    json += "\"wifi_detail\":\"" + codec::json_escape(st.wifi_detail) + "\",";
    json += std::string("\"wifi_upstream\":") + (st.wifi_upstream ? "true" : "false") + ",";
    json += std::string("\"ts_enabled\":") + (st.ts_enabled ? "true" : "false") + ",";
    json += std::string("\"ts_connected\":") + (st.ts_connected ? "true" : "false") + ",";
    json += "\"ts_state\":\"" + codec::json_escape(st.ts_state) + "\",";
    json += "\"ts_vpn_ip\":\"" + codec::json_escape(st.ts_vpn_ip) + "\",";
    json += "\"ts_auth_url\":\"" + codec::json_escape(st.ts_auth_url) + "\",";
    json += std::string("\"gemini_connected\":") + (st.gemini_connected ? "true" : "false") + ",";
    json += std::string("\"loopback\":") + (st.loopback_mode ? "true" : "false") + ",";
    json += "\"active_char_id\":\"" + codec::json_escape(st.active_character_id) + "\",";
    json += "\"active_char_name\":\"" + codec::json_escape(st.active_character_name) + "\",";
    json += "\"active_char_voice\":\"" + codec::json_escape(st.active_character_voice) + "\",";
    json += "\"uptime_sec\":" + std::to_string(st.uptime_sec) + ",";
    json += "\"recordings\":" + std::to_string(st.recordings_count) + ",";
    json += "\"last_rec_ms\":" + std::to_string(st.last_recording_ms) + ",";
    json += "\"last_peak\":" + std::to_string(st.last_peak_amplitude) + ",";
    json += "\"battery_mv\":" + std::to_string(st.battery_mv) + ",";
    json += "\"battery_pct\":" + std::to_string(st.battery_pct) + ",";
    json += "\"free_heap\":" + std::to_string(st.free_heap_bytes) + ",";
    json += "\"free_psram\":" + std::to_string(st.free_psram_bytes) + "}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_test_tone(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self != nullptr && self->cb_.on_test_tone) {
        self->cb_.on_test_tone();
    }
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_recording_wav(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    AudioSnapshot snap{};
    if (self != nullptr && self->cb_.get_wav) {
        snap = self->cb_.get_wav();
    }
    if (snap.samples == nullptr || snap.sample_count == 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No recording available");
        return ESP_OK;
    }

    const uint32_t data_bytes = static_cast<uint32_t>(snap.sample_count * sizeof(int16_t));
    const uint32_t riff_size = 36 + data_bytes;
    const uint32_t byte_rate = snap.sample_rate_hz * sizeof(int16_t);
    const uint16_t block_align = sizeof(int16_t);

    uint8_t hdr[44]{};
    std::memcpy(&hdr[0], "RIFF", 4);
    std::memcpy(&hdr[4], &riff_size, 4);
    std::memcpy(&hdr[8], "WAVE", 4);
    std::memcpy(&hdr[12], "fmt ", 4);
    const uint32_t fmt_size = 16;
    const uint16_t pcm_fmt = 1;
    const uint16_t num_ch = 1;
    const uint16_t bits_per_sample = 16;
    std::memcpy(&hdr[16], &fmt_size, 4);
    std::memcpy(&hdr[20], &pcm_fmt, 2);
    std::memcpy(&hdr[22], &num_ch, 2);
    std::memcpy(&hdr[24], &snap.sample_rate_hz, 4);
    std::memcpy(&hdr[28], &byte_rate, 4);
    std::memcpy(&hdr[32], &block_align, 2);
    std::memcpy(&hdr[34], &bits_per_sample, 2);
    std::memcpy(&hdr[36], "data", 4);
    std::memcpy(&hdr[40], &data_bytes, 4);

    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    esp_err_t err = httpd_resp_send_chunk(req, reinterpret_cast<const char*>(hdr), sizeof(hdr));
    if (err != ESP_OK) {
        return err;
    }

    const auto* bytes = reinterpret_cast<const char*>(snap.samples);
    size_t sent = 0;
    constexpr size_t kSendChunk = 4096;
    while (sent < data_bytes) {
        const size_t n = std::min(kSendChunk, static_cast<size_t>(data_bytes) - sent);
        err = httpd_resp_send_chunk(req, bytes + sent, static_cast<ssize_t>(n));
        if (err != ESP_OK) {
            return err;
        }
        sent += n;
    }
    return httpd_resp_send_chunk(req, nullptr, 0);
}

esp_err_t WebServer::handle_get_config(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    OracleConfig c{};
    if (self != nullptr && self->cb_.get_config) {
        c = self->cb_.get_config();
    }

    std::string json;
    json.reserve(256);
    json += "{";
    json += std::string("\"has_api_key\":") + (c.api_key.empty() ? "false" : "true") + ",";
    json += "\"model\":\"" + codec::json_escape(c.model) + "\",";
    json += "\"mic_gain_shift\":" + std::to_string(c.mic_gain_shift) + ",";
    json += "\"speaker_volume_pct\":" + std::to_string(c.speaker_volume_pct) + ",";
    json += std::string("\"loopback_only\":") + (c.loopback_only ? "true" : "false");
    json += "}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_post_config(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.set_config || !self->cb_.get_config) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 4096, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_OK;
    }

    OracleConfig next = self->cb_.get_config();
    std::string tmp;
    if (codec::json_extract_string(body, "api_key", 0, tmp)) {
        next.api_key = tmp;
    } else {
        next.api_key.clear();
    }
    if (codec::json_extract_string(body, "model", 0, tmp) && !tmp.empty()) {
        next.model = tmp;
    }
    int iv = 0;
    if (json_extract_int(body, "mic_gain_shift", iv)) {
        next.mic_gain_shift = iv;
    }
    if (json_extract_int(body, "speaker_volume_pct", iv)) {
        next.speaker_volume_pct = iv;
    }
    bool bv = false;
    if (json_extract_bool(body, "loopback_only", bv)) {
        next.loopback_only = bv;
    }

    esp_err_t err = self->cb_.set_config(next);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save config");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "saved", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_reset_session(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self != nullptr && self->cb_.on_reset_session) {
        self->cb_.on_reset_session();
    }
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_list_characters(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    std::vector<Character> chars;
    std::string active;
    if (self != nullptr && self->cb_.list_characters) {
        chars = self->cb_.list_characters();
    }
    if (self != nullptr && self->cb_.get_active_character_id) {
        active = self->cb_.get_active_character_id();
    }

    std::string json;
    json.reserve(256 + chars.size() * 256);
    json += "{\"active_id\":\"" + codec::json_escape(active) + "\",\"characters\":[";
    for (size_t i = 0; i < chars.size(); ++i) {
        if (i > 0) json.push_back(',');
        json += "{\"id\":\"" + codec::json_escape(chars[i].id) + "\",";
        json += "\"name\":\"" + codec::json_escape(chars[i].name) + "\",";
        json += "\"voice\":\"" + codec::json_escape(chars[i].voice) + "\",";
        json += "\"context\":\"" + codec::json_escape(chars[i].context) + "\",";
        json += "\"voice_notes\":\"" + codec::json_escape(chars[i].voice_notes) + "\"}";
    }
    json += "]}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_save_character(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.save_character) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 12288, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_OK;
    }

    Character ch;
    codec::json_extract_string(body, "id", 0, ch.id);
    codec::json_extract_string(body, "name", 0, ch.name);
    codec::json_extract_string(body, "voice", 0, ch.voice);
    codec::json_extract_string(body, "context", 0, ch.context);
    codec::json_extract_string(body, "voice_notes", 0, ch.voice_notes);

    bool activate = false;
    json_extract_bool(body, "activate", activate);

    if (ch.name.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Character name is required");
        return ESP_OK;
    }

    std::string saved_id;
    esp_err_t err = self->cb_.save_character(ch, activate, saved_id);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save character");
        return ESP_OK;
    }

    const std::string active = self->cb_.get_active_character_id ? self->cb_.get_active_character_id() : "";
    const std::string resp = "{\"id\":\"" + codec::json_escape(saved_id) +
                             "\",\"active_id\":\"" + codec::json_escape(active) + "\"}";
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp.data(), static_cast<ssize_t>(resp.size()));
}

esp_err_t WebServer::handle_activate_character(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.activate_character) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 512, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_OK;
    }

    std::string id;
    if (!codec::json_extract_string(body, "id", 0, id) || id.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing character id");
        return ESP_OK;
    }

    esp_err_t err = self->cb_.activate_character(id);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Character not found");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "activated", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_delete_character(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.delete_character) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 512, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_OK;
    }

    std::string id;
    if (!codec::json_extract_string(body, "id", 0, id) || id.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing character id");
        return ESP_OK;
    }

    esp_err_t err = self->cb_.delete_character(id);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Character not found");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "deleted", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_list_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    std::vector<WifiNetwork> nets;
    WifiStatusInfo wst{};
    if (self != nullptr && self->cb_.list_wifi) {
        nets = self->cb_.list_wifi();
    }
    if (self != nullptr && self->cb_.get_wifi_status) {
        wst = self->cb_.get_wifi_status();
    }

    std::string json;
    json.reserve(256 + nets.size() * 96);
    json += "{\"status\":{\"connected\":" + std::string(wst.connected ? "true" : "false") +
            ",\"upstream_ok\":" + std::string(wst.upstream_ok ? "true" : "false") +
            ",\"ssid\":\"" + codec::json_escape(wst.ssid) +
            "\",\"ip\":\"" + codec::json_escape(wst.ip_address) +
            "\",\"detail\":\"" + codec::json_escape(wst.state_detail) + "\"},\"networks\":[";
    for (size_t i = 0; i < nets.size(); ++i) {
        if (i > 0) json.push_back(',');
        json += "{\"id\":\"" + codec::json_escape(nets[i].id) +
                "\",\"ssid\":\"" + codec::json_escape(nets[i].ssid) +
                "\",\"has_password\":" + (nets[i].password.empty() ? "false" : "true") + "}";
    }
    json += "]}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_save_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.save_wifi) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 1024, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_OK;
    }

    WifiNetwork net;
    codec::json_extract_string(body, "id", 0, net.id);
    codec::json_extract_string(body, "ssid", 0, net.ssid);
    codec::json_extract_string(body, "password", 0, net.password);
    bool clear_pass = false;
    json_extract_bool(body, "clear_password", clear_pass);

    if (net.ssid.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID is required");
        return ESP_OK;
    }

    std::string out_id;
    esp_err_t err = self->cb_.save_wifi(net, clear_pass, out_id);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save WiFi");
        return ESP_OK;
    }

    const std::string resp = "{\"id\":\"" + codec::json_escape(out_id) + "\"}";
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp.data(), static_cast<ssize_t>(resp.size()));
}

esp_err_t WebServer::handle_move_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.move_wifi) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 256, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_OK;
    }

    std::string id;
    int delta = 0;
    if (!codec::json_extract_string(body, "id", 0, id) || !json_extract_int(body, "delta", delta)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing id or delta");
        return ESP_OK;
    }

    esp_err_t err = self->cb_.move_wifi(id, delta);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Network not found");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_delete_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.delete_wifi) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 256, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_OK;
    }

    std::string id;
    if (!codec::json_extract_string(body, "id", 0, id) || id.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing id");
        return ESP_OK;
    }

    esp_err_t err = self->cb_.delete_wifi(id);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Network not found");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "deleted", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_reconnect_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self != nullptr && self->cb_.reconnect_wifi) {
        self->cb_.reconnect_wifi();
    }
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "reconnecting", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_scan_wifi(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    std::vector<ScannedAp> aps;
    if (self != nullptr && self->cb_.scan_wifi) {
        aps = self->cb_.scan_wifi();
    }

    std::string json = "[";
    for (size_t i = 0; i < aps.size(); ++i) {
        if (i > 0) json.push_back(',');
        json += "{\"ssid\":\"" + codec::json_escape(aps[i].ssid) +
                "\",\"rssi\":" + std::to_string(aps[i].rssi) +
                ",\"open\":" + (aps[i].open ? "true" : "false") + "}";
    }
    json.push_back(']');

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_get_tailscale(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    TailscaleStatus ts{};
    OracleConfig cfg{};
    if (self != nullptr && self->cb_.get_tailscale_status) {
        ts = self->cb_.get_tailscale_status();
    }
    if (self != nullptr && self->cb_.get_config) {
        cfg = self->cb_.get_config();
    }

    std::string json;
    json.reserve(384);
    json += "{\"enabled\":" + std::string(cfg.tailscale_enabled ? "true" : "false") +
            ",\"connected\":" + std::string(ts.connected ? "true" : "false") +
            ",\"has_stored_creds\":" + std::string(ts.has_stored_creds ? "true" : "false") +
            ",\"has_auth_key\":" + std::string(cfg.tailscale_auth_key.empty() ? "false" : "true") +
            ",\"hostname\":\"" + codec::json_escape(cfg.tailscale_hostname) +
            "\",\"state\":\"" + codec::json_escape(ts.state) +
            "\",\"vpn_ip\":\"" + codec::json_escape(ts.vpn_ip) +
            "\",\"auth_url\":\"" + codec::json_escape(ts.auth_url) +
            "\",\"peer_count\":" + std::to_string(ts.peer_count) + "}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), static_cast<ssize_t>(json.size()));
}

esp_err_t WebServer::handle_post_tailscale(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self == nullptr || !self->cb_.set_tailscale_config) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Not configured");
        return ESP_OK;
    }

    std::string body;
    if (read_body(req, 1024, body) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_OK;
    }

    bool enabled = false;
    bool clear_key = false;
    std::string hostname;
    std::string auth_key;
    json_extract_bool(body, "enabled", enabled);
    json_extract_bool(body, "clear_key", clear_key);
    codec::json_extract_string(body, "hostname", 0, hostname);
    codec::json_extract_string(body, "auth_key", 0, auth_key);

    esp_err_t err = self->cb_.set_tailscale_config(enabled, hostname, auth_key, clear_key);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save Tailscale config");
        return ESP_OK;
    }

    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok", HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebServer::handle_reset_tailscale(httpd_req_t* req) {
    auto* self = static_cast<WebServer*>(req->user_ctx);
    if (self != nullptr && self->cb_.reset_tailscale) {
        self->cb_.reset_tailscale();
    }
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok", HTTPD_RESP_USE_STRLEN);
}

} // namespace oracle
