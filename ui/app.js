/* FAV Spoofer - page front end.
 *
 * Two modes, same file:
 *   host    window.chrome.webview exists. Every control posts a flat JSON
 *           message to the C++ side, and every line the engine prints comes
 *           back the same way. Nothing is faked.
 *   preview plain browser. The interface can be opened and clicked without a
 *           host; actions narrate themselves so the flow is visible.
 *
 * Rule of the console: every control the person touches prints a line. Every
 * engine line prints. Every failure prints with what failed and what to do.
 *
 * page -> host:  { cmd, ...payload }
 * host -> page:  { type: "log" | "status" | "busy" | "state", ... }
 */

(() => {
  "use strict";

  const bridge = window.chrome && window.chrome.webview ? window.chrome.webview : null;
  const HAS_HOST = !!bridge;

  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

  /* ------------------------------------------------------------------ state */

  const state = {
    view: "products",
    busy: false,
    drive: "C",
    autoStart: false,
    gamePath: "",
    elevated: false,
    driver: false,
    fw: { uuid: "", cpu: "" },
    vectors: [],
    targets: [],
  };

  const VECTOR_ORDER = [
    { id: "disk",   name: "Spoof Disk Serial",   icon: "disk",   hint: "IOCTL_STORAGE_QUERY_PROPERTY" },
    { id: "unlink", name: "Unlink game traces",  icon: "broom",  hint: "LocalLow · registry · temp · prefetch" },
    { id: "guid",   name: "Gen MachineGuid",     icon: "finger", hint: "HKLM\\SOFTWARE\\Microsoft\\Cryptography" },
    { id: "smbios", name: "Gen SMBIOS + WMI",    icon: "chip",   hint: "system · baseboard · chassis · hardware ids" },
    { id: "mac",    name: "Gen MAC Address",     icon: "wifi",   hint: "current + permanent, per adapter" },
    { id: "volume", name: "Spoof Volume Serial", icon: "drive",  hint: "boot sector, applies on remount" },
    { id: "tpm",    name: "Spoof TPM Identity",  icon: "lock",   hint: "quote key · EK certs · AIK hash" },
  ];

  const TARGET_SEED = [
    ["LocalLow\\Kefir", "DevToDev database, previous device id"],
    ["LocalLow\\Unity", "Unity player cache and logs"],
    ["LocalLow\\Temp", "Unity temp inside LocalLow"],
    ["Kefir registry", "HKCU\\Software\\Kefir (PlayerPrefs)"],
    ["Unity registry", "HKCU\\Software\\Unity"],
    ["Unity graphics key", "UnityGraphicsQuality"],
    ["Kefir machine key", "HKLM\\SOFTWARE\\Kefir"],
    ["Prefetch", "%WINDIR%\\Prefetch\\*.pf"],
    ["User temp", "%TEMP% contents"],
    ["Local temp", "%LOCALAPPDATA%\\Temp"],
    ["Windows temp", "%WINDIR%\\Temp"],
    ["Sentry roaming", "%APPDATA%\\Sentry"],
    ["Sentry local", "%LOCALAPPDATA%\\Sentry"],
    ["EOS storage", "Epic Online Services ids"],
    ["EOS alternate", "Epic Online Services (spaced)"],
    ["Unity analytics", "%LOCALAPPDATA%\\Unity\\Analytics"],
    ["Unity persistent", "UnityAnalytics"],
    ["Unity roaming", "%APPDATA%\\Unity"],
    ["Unity program data", "%PROGRAMDATA%\\Unity"],
    ["Unity cache", "%LOCALAPPDATA%\\Unity\\cache"],
    ["Kefir local", "%LOCALAPPDATA%\\Kefir"],
    ["Kefir roaming", "%APPDATA%\\Kefir"],
    ["Crash dumps", "%LOCALAPPDATA%\\CrashDumps"],
    ["Steam cloud cache", "userdata\\<id>\\4262460"],
  ];

  const ICONS = {
    disk: '<ellipse cx="8" cy="4" rx="5" ry="2"/><path d="M3 4v8c0 1.1 2.2 2 5 2s5-.9 5-2V4"/><path d="M3 8c0 1.1 2.2 2 5 2s5-.9 5-2"/>',
    broom: '<path d="M3 13l3-3M6 10l4-6M10 4l2 2M6 10l3 3"/>',
    finger: '<path d="M8 13V6a2 2 0 0 1 4 0v3M8 9V4a2 2 0 0 0-4 0v6"/>',
    chip: '<rect x="4" y="4" width="8" height="8" rx="1"/><path d="M6 1v3M10 1v3M6 12v3M10 12v3M1 6h3M1 10h3M12 6h3M12 10h3"/>',
    wifi: '<path d="M2 6a9 9 0 0 1 12 0M4.5 8.5a5.5 5.5 0 0 1 7 0M8 12h.01"/>',
    drive: '<rect x="2" y="4" width="12" height="8" rx="1.5"/><path d="M5 8h1M9 8h2"/>',
    lock: '<rect x="3.5" y="7" width="9" height="6.5" rx="1.5"/><path d="M5.8 7V5.2a2.2 2.2 0 0 1 4.4 0V7"/>',
  };

  const hex = (n) => Math.floor(Math.random() * 16 ** n).toString(16).toUpperCase().padStart(n, "0");
  const guid = () => `${hex(8)}-${hex(4)}-4${hex(3)}-${"89AB"[Math.floor(Math.random() * 4)]}${hex(3)}-${hex(12)}`;

  function previewValue(id) {
    switch (id) {
      case "disk": return `WD-WCC${hex(6)}${hex(2)}`;
      case "unlink": return "disk traces + cloud cache";
      case "guid": return guid();
      case "smbios": return hex(12);
      case "mac": return ["02", hex(2), hex(2), hex(2), hex(2), hex(2)].join(":");
      case "volume": return hex(8);
      case "tpm": return "EK + quote key cleared";
      default: return "";
    }
  }

  /* ---------------------------------------------------------------- console */

  const stamp = () => {
    const d = new Date();
    return [d.getHours(), d.getMinutes(), d.getSeconds()]
      .map((n) => String(n).padStart(2, "0")).join(":");
  };

  let lineCount = 0;

  function log(text, kind = "") {
    const body = $("#console-body");
    if (!body) return;

    const line = document.createElement("div");
    line.className = `line ${kind}`.trim();

    const t = document.createElement("time");
    t.textContent = `[${stamp()}]`;
    const p = document.createElement("p");
    p.textContent = text;

    line.append(t, p);
    body.appendChild(line);
    while (body.children.length > 400) body.firstElementChild.remove();
    body.scrollTop = body.scrollHeight;

    lineCount += 1;
    $("#console-count").textContent = `${lineCount} lines`;

    if (kind === "err") setConsoleState("error", "err");
    if (state.busy && chainActive) advanceChain(text);
  }

  function setStatus(text, kind = "") {
    $("#status-text").textContent = text;
    $("#status-dot").className = "dot" + (kind ? " " + kind : "");
  }

  function setConsoleState(text, cls = "") {
    const el = $("#console-state");
    el.textContent = text;
    el.className = "console-state" + (cls ? " " + cls : "");
  }

  function toast(text, kind = "") {
    const wrap = $("#toasts");
    const el = document.createElement("div");
    el.className = "toast " + kind;
    el.textContent = text;
    wrap.appendChild(el);
    setTimeout(() => {
      el.classList.add("out");
      setTimeout(() => el.remove(), 200);
    }, 2400);
  }

  /* ------------------------------------------------------------------ chain */

  const CHAIN_HINTS = [
    /elevat|defender/i,
    /registry identity|Windows identity|winid/i,
    /volume serial|MAC override|adapters/i,
    /disk-serial|driver|disk filter/i,
    /traces cleaned|cleaner done|preview/i,
  ];

  let chainStep = 0;
  /* The five bars describe the spoof chain and nothing else. A clean is a
   * different job on a different page, so it moves state.busy without ever
   * touching chainStep - otherwise pressing Start Clean Selected painted all
   * five bars green and the panel claimed the whole chain had run. */
  let chainActive = false;

  function resetChain() {
    chainStep = 0;
    $$("#chain i").forEach((b) => { b.className = ""; });
    $("#run-state").textContent = "idle";
  }

  function chainLabel() {
    if (chainStep === 0) return "idle";
    if (chainStep >= CHAIN_HINTS.length) return "complete";
    return "running";
  }

  function advanceChain(text) {
    for (let i = chainStep; i < CHAIN_HINTS.length; i++) {
      if (CHAIN_HINTS[i].test(text)) {
        $$("#chain i").forEach((bar, j) => {
          bar.className = j < i ? "done" : j === i ? "active" : "";
        });
        chainStep = i + 1;
        $("#run-state").textContent = chainLabel();
        break;
      }
    }
  }

  function chainComplete() {
    chainStep = CHAIN_HINTS.length;
    $$("#chain i").forEach((b) => { b.className = "done"; });
    $("#run-state").textContent = "complete";
  }

  function setProgress(pct) {
    $("#start-bar").style.width = pct + "%";
  }

  /* ---------------------------------------------------------------- host io */

  function send(msg) {
    if (HAS_HOST) bridge.postMessage(msg);
  }

  function applyState(s) {
    const wasElevated = state.elevated;
    const hadDriver = state.driver;

    state.elevated = !!s.elevated;
    state.driver = !!s.driver;
    state.drive = s.drive || state.drive;
    state.autoStart = !!s.autoStart;
    state.gamePath = s.gamePath || "";
    state.fw.uuid = s.fwUuid || state.fw.uuid;
    state.fw.cpu = s.fwCpu || state.fw.cpu;

    if (Array.isArray(s.vectors)) {
      s.vectors.forEach((v, i) => {
        if (!state.vectors[i]) return;
        state.vectors[i].on = !!v.on;
        if (v.label) state.vectors[i].name = v.label;
        if (v.value) state.vectors[i].value = v.value;
      });
    }
    if (Array.isArray(s.targets)) {
      s.targets.forEach((t, i) => {
        if (!state.targets[i]) return;
        state.targets[i].on = !!t.on;
        if (t.label) state.targets[i].name = t.label;
        if (t.detail) state.targets[i].detail = t.detail;
      });
    }

    const elev = $("#pill-elevation");
    elev.className = "pill" + (state.elevated ? "" : " dim");
    elev.lastChild.nodeValue = state.elevated ? " ELEVATED" : " NOT ELEVATED";

    const drv = $("#pill-driver");
    drv.className = "pill" + (state.driver ? "" : " dim");
    drv.lastChild.nodeValue = state.driver ? " FILTER LIVE" : " DSE ON";

    if (wasElevated !== state.elevated) {
      log(state.elevated ? "[OK] running elevated" : "note - not elevated, registry writes will fail",
          state.elevated ? "ok" : "note");
    }
    if (hadDriver !== state.driver) {
      log(state.driver ? "[OK] disk filter live" : "note - disk filter not loaded (Windows refuses the unsigned driver, 577)",
          state.driver ? "ok" : "note");
    }

    renderAll();
  }

  if (HAS_HOST) {
    bridge.addEventListener("message", (e) => {
      const m = e.data;
      if (!m || !m.type) return;

      if (m.type === "log") {
        log(m.text, m.kind || "");
        if (m.kind === "err") {
          setStatus(m.text, "err");
          toast(m.text, "err");
        }
      } else if (m.type === "status") {
        setStatus(m.text);
      } else if (m.type === "busy") {
        const isChain = m.chain !== false;
        setRunning(!!m.value, isChain);
        if (!isChain && !m.value) $("#run-state").textContent = chainLabel();
      } else if (m.type === "state") {
        applyState(m);
      }
    });
  }

  /* ----------------------------------------------------------------- render */

  function iconSvg(name) {
    return `<svg viewBox="0 0 16 16">${ICONS[name] || ""}</svg>`;
  }

  function renderVectors() {
    const list = $("#vector-list");
    list.innerHTML = "";
    state.vectors.forEach((v) => {
      const row = document.createElement("div");
      row.className = "vector" + (v.on ? "" : " off");
      row.innerHTML = `
        <div class="ico">${iconSvg(v.icon)}</div>
        <div class="meta">
          <b>${v.name}</b>
          <span title="${v.value || v.hint}">${v.on && v.value ? v.value : v.hint}</span>
        </div>
        <label class="switch">
          <input type="checkbox" data-vector="${v.id}" ${v.on ? "checked" : ""} aria-label="${v.name}">
          <i></i>
        </label>`;
      list.appendChild(row);
    });
  }

  function renderTargets() {
    const list = $("#target-list");
    list.innerHTML = "";
    state.targets.forEach((t, i) => {
      const row = document.createElement("div");
      row.className = "target" + (t.on ? "" : " off");
      row.innerHTML = `
        <div class="t-info">
          <b>${t.name}</b>
          <span title="${t.detail}">${t.detail}</span>
        </div>
        <label class="switch sm">
          <input type="checkbox" data-target="${i}" ${t.on ? "checked" : ""} aria-label="${t.name}">
          <i></i>
        </label>`;
      list.appendChild(row);
    });
    updateTargetStats();
  }

  function updateTargetStats() {
    const on = state.targets.filter((t) => t.on).length;
    $("#targets-count").textContent = `${on}/${state.targets.length}`;
    $("#stat-targets").textContent = state.targets.length;
    $("#stat-vectors").textContent = state.vectors.filter((v) => v.on).length;
  }

  function renderSettings() {
    $("#btn-drive").textContent = state.drive + ":";
    $("#opt-autostart").checked = state.autoStart;
    $("#path-value").textContent = state.gamePath || "not set";
    $("#path-value").title = state.gamePath || "";
    $("#fw-uuid").textContent = state.fw.uuid || "-";
    $("#fw-cpu").textContent = state.fw.cpu || "-";
  }

  function renderAll() {
    renderVectors();
    renderTargets();
    renderSettings();
    updateTargetStats();
  }

  /* ------------------------------------------------------------- navigation */

  const TITLES = { products: "Products", cleaner: "Cleaner", settings: "Settings" };

  function switchView(view) {
    if (state.view === view) return;
    state.view = view;
    $$(".nav-item").forEach((b) => b.classList.toggle("active", b.dataset.view === view));
    $$(".view").forEach((v) => v.classList.remove("active"));
    const panel = $(`#view-${view}`);
    panel.classList.add("active");
    $("#view-title").textContent = TITLES[view] || "Products";
    panel.scrollTop = 0;
  }

  /* ---------------------------------------------------------------- actions */

  function selection() {
    return {
      vectors: state.vectors.filter((v) => v.on).map((v) => v.id),
      targets: state.targets.map((t, i) => (t.on ? i : -1)).filter((i) => i >= 0),
    };
  }

  function setRunning(running, chain = true) {
    if (state.busy === running) return;
    state.busy = running;
    chainActive = running && chain;

    const btn = $("#btn-start");
    btn.classList.toggle("running", running);
    $("#btn-clean").toggleAttribute("disabled", running);
    $("#btn-preview").toggleAttribute("disabled", running);
    $("#btn-restore-reg").toggleAttribute("disabled", running);
    setConsoleState(running ? "running" : "idle", running ? "busy" : "");

    if (running) {
      if (chain) {
        resetChain();
        setProgress(8);
        setStatus("applying identity - do not close the game while this runs", "busy");
      }
    } else if (chain) {
      setProgress(100);
      chainComplete();
      setTimeout(() => setProgress(0), 600);
    }
  }

  async function start() {
    if (state.busy) return;
    setRunning(true);
    log("start - whole chain", "ui");
    log(`selection: ${selection().vectors.join(", ") || "none"} · ${selection().targets.length}/${state.targets.length} trace targets`, "ui");

    if (HAS_HOST) {
      send({ cmd: "start", ...selection() });
      return;
    }

    const steps = [
      ["elevated", "ok"],
      ["[OK] Defender exclusion set", "ok"],
      ["[OK] registry identity written - SMBIOS serials, MachineGuid, ProductId", "ok"],
      ["[OK] Windows identity - MachineGuid, ProductId, SQM MachineId, install stamps", "ok"],
      ["[OK] volume serial written - applies on remount", "ok"],
      ["[OK] MAC override written, adapters restarted", "ok"],
      ["note - disk filter unavailable (577), serial unchanged", "note"],
      ["[OK] traces cleaned - 14 removed, 3 locked, 7 absent", "ok"],
      ["done - close the game and launch it again", "ok"],
    ];
    for (const [text, kind] of steps) {
      log(text, kind);
      setProgress(Math.min(96, Number.parseInt($("#start-bar").style.width || "0", 10) + 10));
      await sleep(200);
    }
    setStatus("done - restart the game, no reboot required");
    setRunning(false);
    toast("Chain complete", "ok");
  }

  async function runClean(selectedOnly) {
    if (state.busy) return;
    const picks = selection().targets;
    if (!picks.length) {
      log("error - nothing selected in the cleaner, tick at least one target", "err");
      toast("Nothing selected", "err");
      return;
    }

    setRunning(true, false);
    $("#run-state").textContent = selectedOnly ? "cleaning" : "preview";
    log(`${selectedOnly ? "clean" : "preview"} - ${picks.length} target(s)`, "ui");

    if (HAS_HOST) {
      send({ cmd: selectedOnly ? "clean" : "preview", targets: picks });
      return;
    }

    for (const i of picks) {
      log(`${selectedOnly ? "removed" : "present"}: ${state.targets[i].name}`, selectedOnly ? "ok" : "dry");
      await sleep(40);
    }
    log(selectedOnly ? `traces cleaned - ${picks.length} removed` : `preview - ${picks.length} present`,
        selectedOnly ? "ok" : "dry");
    setStatus(selectedOnly ? "cleaner done" : "preview complete");
    setRunning(false, false);
    $("#run-state").textContent = chainLabel();
  }

  function simple(cmd, text, payload) {
    log(`action: ${cmd}`, "ui");
    if (HAS_HOST) send({ cmd, ...(payload || {}) });
    else log(text, "ok");
  }

  function pushSelection() {
    send({ cmd: "vectors", vectors: selection().vectors });
    send({ cmd: "targets", targets: selection().targets });
  }

  /* ------------------------------------------------------------------- bind */

  function init() {
    state.vectors = VECTOR_ORDER.map((v) => ({ ...v, on: true, value: previewValue(v.id) }));
    state.targets = TARGET_SEED.map(([name, detail]) => ({ name, detail, on: true }));
    state.fw.uuid = guid();
    state.fw.cpu = hex(16);
    renderAll();
  }

  function bind() {
    $("#nav").addEventListener("click", (e) => {
      const btn = e.target.closest(".nav-item");
      if (btn) switchView(btn.dataset.view);
    });

    document.addEventListener("change", (e) => {
      const t = e.target;

      if (t.dataset.vector) {
        const v = state.vectors.find((x) => x.id === t.dataset.vector);
        if (!v) return;
        v.on = t.checked;
        renderVectors();
        updateTargetStats();
        log(`vector ${v.name}: ${v.on ? "on" : "off"}`, "ui");
        pushSelection();
      } else if (t.dataset.target !== undefined) {
        const i = Number(t.dataset.target);
        const target = state.targets[i];
        if (!target) return;
        target.on = t.checked;
        updateTargetStats();
        log(`target ${target.name}: ${target.on ? "on" : "off"}`, "ui");
        pushSelection();
      } else if (t.id === "opt-autostart") {
        state.autoStart = t.checked;
        log(`driver auto start: ${state.autoStart ? "on" : "off"}`, "ui");
        simple("autostart", `[OK] service start type: ${state.autoStart ? "AUTO_START" : "DEMAND_START"}`,
               { value: state.autoStart });
      }
    });

    $("#btn-start").addEventListener("click", start);
    $("#btn-clean").addEventListener("click", () => runClean(true));
    $("#btn-preview").addEventListener("click", () => runClean(false));

    $("#btn-restore-reg").addEventListener("click", () =>
      simple("restore-reg", "[OK] registry traces restored from the journal"));
    $("#btn-restore-all").addEventListener("click", () =>
      simple("restore-all", "[OK] Windows identity restored from the journal"));

    $("#btn-diagnose").addEventListener("click", () => {
      switchView("settings");
      simple("diagnose", "diagnostics - every subsystem reported above");
    });

    $("#btn-reset").addEventListener("click", () => {
      state.vectors.forEach((v) => { v.on = true; v.value = previewValue(v.id); });
      state.targets.forEach((t) => { t.on = true; });
      renderAll();
      simple("reset", "[OK] options reset - every vector on, identity regenerated");
      toast("Options reset", "ok");
    });

    $("#btn-drive").addEventListener("click", () => {
      const c = state.drive.charCodeAt(0);
      state.drive = String.fromCharCode(c >= 90 ? 65 : c + 1);
      renderSettings();
      log(`boot volume: ${state.drive}:`, "ui");
      send({ cmd: "drive", value: state.drive });
    });

    $("#btn-path-set").addEventListener("click", () => {
      log("action: pick game folder", "ui");
      if (HAS_HOST) { send({ cmd: "path-set" }); return; }
      const value = window.prompt("Game folder", state.gamePath || "C:\\Program Files (x86)\\Steam\\steamapps\\common\\");
      if (value === null) return;
      state.gamePath = value.trim();
      renderSettings();
    });

    $("#btn-path-clear").addEventListener("click", () => {
      state.gamePath = "";
      renderSettings();
      simple("path-clear", "[OK] saved game path cleared");
    });

    $("#btn-find-path").addEventListener("click", () => {
      log("action: find game folder", "ui");
      if (HAS_HOST) { send({ cmd: "find-path" }); return; }
      log("note - game folder not found in preview mode", "note");
    });

    $("#btn-regen").addEventListener("click", () => {
      log("action: regenerate firmware ids", "ui");
      if (HAS_HOST) { send({ cmd: "regen-fw" }); return; }
      state.fw.uuid = guid();
      state.fw.cpu = hex(16);
      renderSettings();
      toast("Firmware IDs regenerated");
    });

    document.addEventListener("click", (e) => {
      const copy = e.target.closest("[data-copy]");
      if (!copy) return;
      const id = copy.dataset.copy;
      const text = document.getElementById(id).textContent;
      log(`copy ${id}: ${text}`, "ui");
      if (HAS_HOST) {
        send({ cmd: "copy", what: id === "fw-cpu" ? "cpu" : "uuid" });
        return;
      }
      navigator.clipboard?.writeText(text).then(() => toast("Copied to clipboard")).catch(() => {});
    });

    $("#btn-clear").addEventListener("click", () => {
      $("#console-body").innerHTML = "";
      lineCount = 0;
      $("#console-count").textContent = "0 lines";
    });

    // Borderless host: the bar drags, the dots minimise and close.
    $("#win-min").addEventListener("click", () => send({ cmd: "mintab" }));
    $("#win-close").addEventListener("click", () => send({ cmd: "closetab" }));
    $("#topbar-drag").addEventListener("mousedown", (e) => {
      if (e.button !== 0) return;
      if (e.target.closest("button")) return;
      send({ cmd: "drag" });
    });

    document.addEventListener("keydown", (e) => {
      if (e.target.matches("input, textarea")) return;
      if (e.key === "1") switchView("products");
      if (e.key === "2") switchView("cleaner");
      if (e.key === "3") switchView("settings");
      if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) start();
    });
  }

  function tickClock() {
    const d = new Date();
    $("#clock").textContent = [d.getHours(), d.getMinutes(), d.getSeconds()]
      .map((n) => String(n).padStart(2, "0")).join(":");
  }

  /* ------------------------------------------------------------------- boot */

  init();
  bind();
  tickClock();
  setInterval(tickClock, 1000);

  if (HAS_HOST) {
    setStatus("ready - press Start Spoofer");
    log("interface ready, host bridge attached", "note");
    send({ cmd: "ready" });
  } else {
    setStatus("preview mode - no host attached, actions are narrated");
    log("preview mode - no host bridge", "note");
    log("driver signing enforcement is never touched", "note");
    log("ready - close the game before applying", "note");
  }
})();
