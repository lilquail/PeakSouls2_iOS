"use strict";
const $ = id => document.getElementById(id);
let online = false, busy = false, polling = false, mode = "results", crash = null, shot = null, shotUrl = null;
let selection = 0, currentBuild = null;
let preparedBuild = null;

function message(text, state = "") {
  $("message").textContent = text;
  $("message").className = state;
}

function ready() {
  const text = $("paste").value.trim();
  const lines = text.split(/\r?\n/);
  const startup = lines[0].includes(" | Scholar startup · iOS ");
  const isDirect = lines.some(line => line.startsWith("Direct Valve Steamworks:")) &&
    lines.some(line => /^Relaunch \d+, exit requested [01], code \d+$/.test(line));
  const isCheckpoint = lines.length >= 2 && /^(Reached the compiled entry\.|Stopped by user at )/.test(lines[1]);
  const recovered = lines[0].includes(" | Recovered crash log · iOS ") &&
    lines[1]?.startsWith("Previous session ") && lines.includes("Session log:") &&
    lines.some(line => /^\[(?:\+\d+\.\d+s\]\[|fault\])/.test(line));
  const valid = /^PeakSouls \d{2,4} · [0-9A-F]{8} \| .{1,100}$/.test(lines[0]) &&
    lines.length >= 3 && lines.length <= 320 && lines.every(line => line.length <= 512) &&
    (startup || recovered ? text.length <= 24000 && (recovered || isDirect || isCheckpoint) :
      lines.length <= 40 && text.length <= 2400 && /^(ALL PASSED|FAILED)$/.test(lines[1]) && /^CPU \d+\/\d+$/.test(lines[2]));
  const mismatch = crash && currentBuild && (crash.meta.slice_uuid && currentBuild.executableUUID
    ? crash.meta.slice_uuid.toLowerCase() !== currentBuild.executableUUID
    : crash.meta.app_version !== "?" && crash.meta.app_version !== currentBuild.version);
  $("mismatch").hidden = !mismatch;
  if (mismatch) {
    const warning = "Different build. Windows has v" + currentBuild.version + " (" + currentBuild.build +
      "). Check the crash time below or choose a newer file.";
    if ($("mismatch").textContent !== warning) $("mismatch").textContent = warning;
  }
  $("send").disabled = busy || !online || !(mode === "results" ? valid : mode === "crash" ? crash : shot);
  $("send").textContent = busy ? "Sending…" : mode === "results" ? "Send results" :
    mode === "shot" ? "Send screenshot" :
    mismatch ? "Send different build anyway" : "Send summary";
  $("paste").disabled = $("file").disabled = $("shotFile").disabled =
    $("crashTab").disabled = $("resultsTab").disabled = $("shotTab").disabled = busy;
}

function tab(next) {
  mode = next;
  for (const id of ["results", "crash", "shot"]) {
    $(id).hidden = id !== mode;
    $(id + "Tab").setAttribute("aria-pressed", String(id === mode));
  }
  message("");
  ready();
}

async function request(path, init, timeout, read = response => response.json()) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeout);
  try {
    const response = await fetch(path, { ...init, cache: "no-store", signal: controller.signal });
    if (!response.ok) throw new Error(String(response.status));
    return await read(response);
  } finally {
    clearTimeout(timer);
  }
}

// Check for transfer errors even on private HTTP pages without Web Crypto.
function crc32(bytes) {
  const table = new Uint32Array(256);
  for (let i = 0; i < table.length; i++) {
    let c = i;
    for (let bit = 0; bit < 8; bit++) c = (c >>> 1) ^ ((c & 1) ? 0xedb88320 : 0);
    table[i] = c;
  }
  let sum = 0xffffffff;
  for (const byte of bytes) sum = table[(sum ^ byte) & 255] ^ (sum >>> 8);
  return ~sum >>> 0;
}

async function readIpa(response, selected) {
  const data = await response.arrayBuffer();
  if (data.byteLength !== selected.size || crc32(new Uint8Array(data)) !== selected.crc32) {
    throw new Error("Incomplete transfer");
  }
  return new Blob([data], {type: "application/octet-stream"});
}

function showDownload() {
  if (!currentBuild) return;
  const same = preparedBuild === currentBuild.build;
  $("prepare").hidden = same;
  $("download").hidden = same;
  if (!$("prepare").disabled) {
    $("prepare").textContent = preparedBuild ? "Prepare build " + currentBuild.build : "Prepare download";
  }
  $("buildNote").textContent = same ? "" : "Using WireGuard? Prepare the download here before switching VPNs.";
}

$("prepare").onclick = async () => {
  const selected = currentBuild;
  if (!selected || $("prepare").disabled) return;
  const name = $("download").download;
  $("prepare").disabled = true;
  $("prepare").textContent = "Fetching " + selected.build + "…";
  $("transferError").hidden = true;
  try {
    const ipa = await request(name, {mode: "same-origin"}, 60000, response => readIpa(response, selected));
    // Keep the prepared file available across status polls and VPN changes.
    const save = $("saveIpa");
    const previous = save.href;
    save.href = URL.createObjectURL(ipa);
    save.download = name;
    if (previous) URL.revokeObjectURL(previous);
    preparedBuild = selected.build;
    $("verified").textContent = preparedBuild + " · " + selected.size.toLocaleString() + " bytes checked";
    $("prepared").hidden = false;
  } catch {
    $("transferError").textContent = "Couldn’t verify " + selected.build + ". Check the VPN and retry, or use a direct download.";
    $("transferError").hidden = false;
  } finally {
    $("prepare").disabled = false;
    showDownload();
  }
};

async function refresh() {
  if (polling || document.hidden) return;
  polling = true;
  try {
    const state = await request("status", {}, 4500);
    online = true;
    currentBuild = state.phase === "ready" ? state : null;
    $("connection").textContent = "PC connected";
    $("connection").className = "online";
    $("expiry").textContent = state.seconds === null ? "Until PC stops" : Math.ceil(state.seconds / 60) + " min left";
    $("actions").hidden = state.phase !== "ready";
    if (state.phase === "ready") {
      const name = "PeakSoulsProbe-" + state.build + ".ipa";
      const url = new URL(name, location.href).href;
      $("phase").textContent = "BUILD " + state.build;
      $("title").textContent = "Device test " + String(state.test).padStart(2, "0");
      $("version").textContent = "v" + state.version + "   ·   " + Math.ceil(state.size / 1000) + " kB";
      // The generic AltStore scheme is also registered by PAL.
      $("install").href = "altstore-classic://install?url=" + encodeURIComponent(url);
      $("download").href = url;
      $("download").download = name;
      showDownload();
    } else {
      const failed = state.phase === "failed";
      $("phase").textContent = "WINDOWS BUILD";
      $("title").textContent = failed ? "Checks failed" : "Building…";
      $("version").textContent = failed ? "Download paused" : "Running checks";
      $("buildNote").textContent = failed ? "Check the terminal on your PC. Your last good build is still on disk."
        : "Keep this tab open. The new build will appear when it passes.";
    }
  } catch {
    online = false;
    currentBuild = null;
    $("connection").textContent = "Offline";
    $("connection").className = "offline";
    $("actions").hidden = true;
    $("expiry").textContent = "";
    $("phase").textContent = "SESSION OFFLINE";
    $("title").textContent = preparedBuild ? "Ready to save" : "PC unavailable";
    $("version").textContent = "Reconnecting…";
    $("buildNote").textContent = preparedBuild ? "You can still save the checked build from this tab. Don’t reload it."
      : "Check Wi-Fi or WireGuard. If the session ended, restart Dev.cmd and scan the new QR code.";
  } finally {
    polling = false;
    ready();
  }
}

// Project Apple's two JSON objects into a small allowlist on the phone.
// The raw file, device identifiers, paths and register values stay here.
function extract(header, body) {
  const name = "PeakSoulsProbe";
  if (header.bug_type !== "309" || (header.app_name || header.name) !== name || body.procName !== name)
    throw new Error("Wrong app");
  const label = (value, limit = 80) => {
    const s = String(value ?? "").slice(0, limit);
    return /^[a-zA-Z0-9_$.+:\[\]<>() -]+$/.test(s) ? s : "?";
  };
  const images = body.usedImages || [];
  const uuid = images.find(i => i.name === name)?.uuid || header.slice_uuid;
  const meta = { app_name: name, bug_type: "309", app_version: label(header.app_version, 16) };
  if (/^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i.test(uuid)) meta.slice_uuid = uuid;
  const usedImages = [];
  const frames = stack => {
    const kept = [];
    for (const [index, frame] of (stack || []).entries()) {
      const image = images[frame.imageIndex];
      if (!image || (index >= 3 && image.name !== name) ||
          !Number.isSafeInteger(frame.imageOffset) || frame.imageOffset < 0) continue;
      const imageIndex = usedImages.push({name: label(image.name, 40)}) - 1;
      kept.push({imageIndex, imageOffset: frame.imageOffset, symbol: label(frame.symbol), originalIndex: index});
      if (kept.length === 5) break;
    }
    return kept;
  };
  const thread = body.threads?.[body.faultingThread] || body.threads?.find(t => t.triggered);
  const exception = { type: label(body.exception?.type), signal: label(body.exception?.signal) };
  if (body.exception?.subtype) exception.subtype = label(body.exception.subtype);
  const termination = { namespace: label(body.termination?.namespace), code: label(body.termination?.code, 16) };
  const data = {procName: name, usedImages, exception, termination,
    threads: [{triggered: true, frames: frames(thread?.frames)}],
    lastExceptionBacktrace: frames(body.lastExceptionBacktrace)};
  return {kind: "crash", meta, data};
}

function showCrash({meta, data}, timestamp) {
  const lines = ["PeakSoulsProbe " + meta.app_version, data.exception.type + " · " + data.exception.signal,
    data.termination.namespace + " " + data.termination.code];
  // Keep the original device time in the preview only.
  const time = /^(\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2})/.exec(timestamp);
  if (time) lines.splice(1, 0, "Crashed " + time[1]);
  if (data.exception.subtype) lines.push(data.exception.subtype);
  for (const f of [...data.lastExceptionBacktrace, ...data.threads[0].frames]) {
    lines.push(data.usedImages[f.imageIndex].name + " +0x" + f.imageOffset.toString(16) + "  " + f.symbol);
  }
  $("preview").textContent = lines.join("\n");
  $("preview").hidden = false;
  $("pickText").textContent = "Choose a different file";
  message("Includes the app build UUID so Windows can find the matching IPA.");
}

$("file").onchange = async () => {
  const id = ++selection;
  const file = $("file").files[0];
  $("file").value = "";
  crash = null;
  $("preview").hidden = true;
  $("pickText").textContent = "Choose .ips file";
  message("");
  ready();
  if (!file) return;
  if (!/\.ips$/i.test(file.name) || file.size > 16 * 1024 * 1024)
    return message("Choose one PeakSoulsProbe .ips file up to 16 MB.", "error");
  try {
    const first = await file.slice(0, 65536).text();
    const end = first.indexOf("\n");
    if (end < 0) throw new Error();
    const header = JSON.parse(first.slice(0, end));
    if (header.bug_type !== "309" || (header.app_name || header.name) !== "PeakSoulsProbe")
      throw new Error();
    const raw = await file.text();
    if (selection !== id) return;
    crash = extract(header, JSON.parse(raw.slice(end + 1)));
    showCrash(crash, header.timestamp);
  } catch {
    if (selection === id) message("Choose a PeakSoulsProbe crash report from Analytics Data.", "error");
  }
  ready();
};

function clearShot() {
  shot = null;
  if (shotUrl) { URL.revokeObjectURL(shotUrl); shotUrl = null; }
  $("shotPreview").hidden = true;
  $("shotPreview").removeAttribute("src");
  $("shotPickText").textContent = "Choose screenshot";
}

function setShot(blob) {
  clearShot();
  if (!blob) return ready();
  const mime = blob.type || "";
  if (!/^image\/(png|jpeg|webp|heic|heif)$/.test(mime)) {
    message("Choose or paste a PNG, JPEG, WebP or HEIC image.", "error");
    return ready();
  }
  if (blob.size <= 0 || blob.size > 16 * 1024 * 1024) {
    message("Screenshot must be up to 16 MB.", "error");
    return ready();
  }
  shot = blob;
  shotUrl = URL.createObjectURL(blob);
  $("shotPreview").src = shotUrl;
  $("shotPreview").hidden = false;
  $("shotPickText").textContent = "Choose a different screenshot";
  message(Math.ceil(blob.size / 1024) + " kB · " + mime.slice(6).toUpperCase());
  ready();
}

$("shotFile").onchange = () => {
  const file = $("shotFile").files[0];
  $("shotFile").value = "";
  setShot(file || null);
};

function handleImagePaste(event) {
  const items = event.clipboardData?.items;
  if (!items) return;
  for (const item of items) {
    if (item.kind === "file" && item.type.startsWith("image/")) {
      event.preventDefault();
      if (mode !== "shot") tab("shot");
      setShot(item.getAsFile());
      $("shotPaste").textContent = "";
      return;
    }
  }
}

$("shotPaste").addEventListener("paste", handleImagePaste);
$("shotPaste").addEventListener("input", () => { $("shotPaste").textContent = ""; });
document.addEventListener("paste", event => {
  if (event.target === $("shotPaste") || event.target === $("paste")) return;
  handleImagePaste(event);
});

$("resultsTab").onclick = () => tab("results");
$("crashTab").onclick = () => tab("crash");
$("shotTab").onclick = () => tab("shot");
$("paste").oninput = () => {
  ready();
  message($("paste").value && online && $("send").disabled ? "Paste the full report from Copy details or Copy results." : "");
};
$("send").onclick = async () => {
  busy = true;
  ready();
  message("");
  try {
    if (mode === "shot") {
      const reply = await request("screenshot", {
        method: "POST",
        headers: {"Content-Type": shot.type},
        body: shot,
      }, 30000);
      message("Saved on Windows · " + reply.file, "ok");
      clearShot();
    } else {
      const payload = mode === "results" ? {kind: mode, text: $("paste").value.trim()} : crash;
      const reply = await request("report", {method: "POST", headers: {"Content-Type": "application/json"},
        body: JSON.stringify(payload)}, 10000);
      const build = reply.match === "unknown" ? "no matching IPA" :
        "build " + reply.build + (reply.match === "other" ? " (different build)" : "");
      message("Saved on Windows · " + build, reply.match === "current" ? "ok" : "error");
      if (mode === "results") $("paste").value = "";
      else {
        crash = null;
        $("preview").hidden = true;
        $("pickText").textContent = "Choose .ips file";
      }
    }
  } catch (error) {
    message(error.message === "400" ? "Check the report format and build ID on your PC."
      : "Couldn’t send. Check that the session is still running and try again.", "error");
  } finally {
    busy = false;
    ready();
  }
};
document.addEventListener("visibilitychange", refresh);
window.addEventListener("pageshow", refresh);
setInterval(refresh, 3000);
refresh();
