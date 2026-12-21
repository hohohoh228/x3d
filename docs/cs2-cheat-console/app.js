/* x3d://cs2 — interactive Cheat Console mockup */
(() => {
  "use strict";

  const TABS = [
    { id: "VISION", num: "[01]", label: "VISION" },
    { id: "MOVEMENT", num: "[02]", label: "MOVEMENT" },
    { id: "COMBAT", num: "[03]", label: "COMBAT" },
    { id: "HUD", num: "[04]", label: "HUD" },
    { id: "LOADOUT", num: "[05]", label: "LOADOUT" },
    { id: "CUSTOM", num: "[06]", label: "CUSTOM" },
  ];

  const COLOR_CHOICES = [
    { id: "red", name: "RED", hex: "#FF2E3B" },
    { id: "rose", name: "ROSE", hex: "#FF6B78" },
    { id: "bone", name: "BONE", hex: "#FFD9DB" },
  ];

  const RANGE_LIMITS = {
    BOX_ESP: { min: 10, max: 80, step: 5, unit: "m" },
    GLOW_TRACE: { min: 10, max: 60, step: 5, unit: "m" },
    SKELETON: { min: 10, max: 70, step: 5, unit: "m" },
    HEALTH_BAR: { min: 10, max: 80, step: 5, unit: "m" },
    WEAPONS: { min: 10, max: 80, step: 5, unit: "m" },
    RADAR_HACK: { min: 10, max: 90, step: 5, unit: "m" },
    BHOP: { min: 15, max: 80, step: 5, unit: "m" },
    AIMBOT: { min: 10, max: 80, step: 5, unit: "m" },
    WATERMARK: { min: 10, max: 90, step: 5, unit: "m" },
    SKIN_CHANGER: { min: 10, max: 80, step: 5, unit: "m" },
    DEFAULT: { min: 10, max: 80, step: 5, unit: "m" },
  };

  const ABILITY_DEFS = [
    // ----------------------------------------------------------------- VISION
    {
      id: "box_esp", tab: "VISION", name: "BOX_ESP",
      desc: "Draw a tight hitbox box around enemy players.",
      cost: 2, overhead: "0.4ms", state: "on", expanded: true,
      options: { color: "red", range: 40, intensity: 3 },
      counterplay: "Enemy team sees: nothing on their HUD — boxes are client-side only. On stream: hidden only when STREAM_PROOF is enabled.",
      log: "BOX_ESP linked",
    },
    {
      id: "glow_trace", tab: "VISION", name: "GLOW_TRACE",
      desc: "Tint enemy silhouettes with a soft neon rim glow.",
      cost: 1, overhead: "0.2ms", state: "on", expanded: false,
      options: { color: "red", range: 45, intensity: 2 },
      counterplay: "Enemy team sees: nothing — glow is a local overlay only. Spectators can see it if STREAM_PROOF is off.",
      log: "GLOW_TRACE linked",
    },
    {
      id: "skeleton_reveal", tab: "VISION", name: "SKELETON",
      desc: "Render enemy bone rigs through walls in real time.",
      cost: 1, overhead: "0.3ms", state: "off", expanded: false,
      options: { color: "bone", range: 35, intensity: 3 },
      counterplay: "Enemy team sees: nothing client-side. Fades out with FADE SPEED when a player leaves your view.",
      log: "SKELETON armed",
    },
    {
      id: "health_bar", tab: "VISION", name: "HEALTH_BAR",
      desc: "Draw a horizontal health bar under each enemy box.",
      cost: 1, overhead: "0.1ms", state: "on", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — health bars are rendered locally over the game window.",
      log: "HEALTH_BAR linked",
    },
    {
      id: "weapons", tab: "VISION", name: "WEAPONS",
      desc: "Print the active weapon name under each player.",
      cost: 1, overhead: "0.1ms", state: "on", expanded: false,
      options: { color: "rose", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — weapon labels are local overlay only.",
      log: "WEAPONS linked",
    },
    {
      id: "radar_hack", tab: "VISION", name: "RADAR_HACK",
      desc: "Reveal enemy positions on the radar minimap.",
      cost: 2, overhead: "0.6ms", state: "locked", reason: "disabled in this build", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing; radar hack is disabled in this build.",
      log: "RADAR_HACK disabled in this build",
    },

    // --------------------------------------------------------------- MOVEMENT
    {
      id: "bhop", tab: "MOVEMENT", name: "BHOP",
      desc: "Auto-jump on landing to preserve bunny-hop speed.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing local; movement remains visible through normal player prediction.",
    },
    {
      id: "auto_strafe", tab: "MOVEMENT", name: "AUTO_STRAFE",
      desc: "Optimise air strafing while jumping.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "bone", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing local; a sharp air turn in the movement trace.",
    },
    {
      id: "fast_ladder", tab: "MOVEMENT", name: "FAST_LADDER",
      desc: "Increase ladder climb speed while moving diagonally.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "rose", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing local; ladder movement appears slightly faster.",
    },
    {
      id: "silent_step", tab: "MOVEMENT", name: "SILENT_STEP",
      desc: "Suppress local footstep audio cues.",
      cost: 2, overhead: "0.1ms", state: "locked", reason: "insufficient points", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing; their client still renders its own audio for your movement.",
    },

    // ----------------------------------------------------------------- COMBAT
    {
      id: "aimbot", tab: "COMBAT", name: "AIMBOT",
      desc: "Assist aim toward the nearest visible enemy.",
      cost: 3, overhead: "0.8ms", state: "off", expanded: false,
      options: { color: "red", range: 30, intensity: 2 },
      counterplay: "Enemy team sees: nothing client-side; only the resulting flick on your shot.",
    },
    {
      id: "triggerbot", tab: "COMBAT", name: "TRIGGERBOT",
      desc: "Fire automatically when a hostile crosses the reticle.",
      cost: 2, overhead: "0.2ms", state: "off", expanded: false,
      options: { color: "rose", range: 25, intensity: 3 },
      counterplay: "Enemy team sees: nothing client-side; the shot timing appears fast in the kill replay.",
    },
    {
      id: "recoil_control", tab: "COMBAT", name: "RECOIL_CONTROL",
      desc: "Compensate weapon recoil while firing.",
      cost: 2, overhead: "0.2ms", state: "off", expanded: false,
      options: { color: "bone", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing client-side; spray patterns look unusually tight.",
    },
    {
      id: "hit_marker", tab: "COMBAT", name: "HIT_MARKER",
      desc: "Show a compact damage marker on confirmed hits.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — the hit marker is local HUD feedback only.",
    },

    // -------------------------------------------------------------------- HUD
    {
      id: "watermark", tab: "HUD", name: "WATERMARK",
      desc: "Show real game FPS, ping and offsets timestamp.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing; on stream it is hidden by STREAM_PROOF.",
    },
    {
      id: "keybind_hud", tab: "HUD", name: "KEYBIND_HUD",
      desc: "Show the active keybind list in the corner.",
      cost: 1, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "rose", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — local overlay element.",
    },
    {
      id: "active_features", tab: "HUD", name: "ACTIVE_FEATURES",
      desc: "Show a compact strip of enabled modules.",
      cost: 0, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "bone", range: 40, intensity: 1 },
      counterplay: "Enemy team sees: nothing — local overlay element.",
    },
    {
      id: "spectator_alert", tab: "HUD", name: "SPECTATOR_ALERT",
      desc: "Warn when OBS or a capture window is detected.",
      cost: 0, overhead: "0.1ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing; stream-proof mode hides ESP while OBS is active.",
    },

    // ---------------------------------------------------------------- LOADOUT
    {
      id: "skin_changer", tab: "LOADOUT", name: "SKIN_CHANGER",
      desc: "Change local weapon skins without touching the server.",
      cost: 2, overhead: "0.4ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: normal default skins; changes are local only.",
    },
    {
      id: "knife_model", tab: "LOADOUT", name: "KNIFE_MODEL",
      desc: "Override the local knife model and finish.",
      cost: 1, overhead: "0.2ms", state: "off", expanded: false,
      options: { color: "bone", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: the knife model you actually own on the server.",
    },
    {
      id: "glove_skin", tab: "LOADOUT", name: "GLOVE_SKIN",
      desc: "Override glove appearance locally.",
      cost: 1, overhead: "0.2ms", state: "off", expanded: false,
      options: { color: "rose", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: default gloves; visual change is local.",
    },
    {
      id: "agent_swap", tab: "LOADOUT", name: "AGENT_SWAP",
      desc: "Swap the local player agent model.",
      cost: 2, overhead: "0.3ms", state: "locked", reason: "insufficient points", expanded: false,
      options: { color: "red", range: 40, intensity: 3 },
      counterplay: "Enemy team sees: your real server-side agent model.",
    },

    // ----------------------------------------------------------------- CUSTOM
    {
      id: "bind_editor", tab: "CUSTOM", name: "BIND_EDITOR",
      desc: "Edit keybinds without leaving the match.",
      cost: 0, overhead: "0.0ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — local console preference.",
    },
    {
      id: "profile_sync", tab: "CUSTOM", name: "PROFILE_SYNC",
      desc: "Save and reload up to five loadout profiles.",
      cost: 0, overhead: "0.0ms", state: "off", expanded: false,
      options: { color: "bone", range: 40, intensity: 1 },
      counterplay: "Enemy team sees: nothing — local console preference.",
    },
    {
      id: "glitch_timing", tab: "CUSTOM", name: "GLITCH_TIMING",
      desc: "Tune panel open flicker below 150ms.",
      cost: 0, overhead: "0.0ms", state: "off", expanded: false,
      options: { color: "rose", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — local console preference.",
    },
    {
      id: "keycap_theme", tab: "CUSTOM", name: "THEME_EDITOR",
      desc: "Adjust accent, scanlines and terminal glow.",
      cost: 0, overhead: "0.0ms", state: "off", expanded: false,
      options: { color: "red", range: 40, intensity: 2 },
      counterplay: "Enemy team sees: nothing — local console preference.",
    },
  ];

  const MAX_BUDGET = 8;

  let activeTab = "VISION";
  let activeProfile = 0;
  let searchQuery = "";
  let kbIndex = 0;
  let kbFocusVisible = false;
  let closed = false;
  let tooltipAbilityId = null;
  let budgetWarnTimer = null;
  let typeTimer = null;
  let profileDirty = false;

  const logEntries = [
    "BOX_ESP linked",
    "GLOW_TRACE linked",
    "offsets 2026-12-08 loaded",
    "round 3 live",
    "profile_01 loaded",
  ];

  const clone = (value) => JSON.parse(JSON.stringify(value));
  let abilities = clone(ABILITY_DEFS);

  const profiles = Array.from({ length: 5 }, (_, i) => ({
    name: `profile_${String(i + 1).padStart(2, "0")}`,
    snapshot: null,
  }));

  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

  function makePreset(mutate) {
    const snap = clone(ABILITY_DEFS);
    if (mutate) mutate(snap);
    return snap;
  }
  profiles[0].snapshot = clone(ABILITY_DEFS);
  profiles[1].snapshot = makePreset((list) => {
    const byId = Object.fromEntries(list.map((a) => [a.id, a]));
    byId.box_esp.expanded = true;
    byId.glow_trace.state = "off";
    byId.skeleton_reveal.state = "on";
    byId.health_bar.state = "off";
    byId.weapons.state = "off";
  });
  profiles[2].snapshot = makePreset((list) => {
    const byId = Object.fromEntries(list.map((a) => [a.id, a]));
    byId.box_esp.state = "off";
    byId.box_esp.expanded = false;
    byId.glow_trace.state = "on";
    byId.skeleton_reveal.state = "on";
    byId.health_bar.state = "on";
    byId.weapons.state = "off";
  });
  profiles[3].snapshot = makePreset((list) => {
    const byId = Object.fromEntries(list.map((a) => [a.id, a]));
    byId.box_esp.state = "on";
    byId.box_esp.expanded = true;
    byId.glow_trace.state = "on";
    byId.skeleton_reveal.state = "off";
    byId.health_bar.state = "on";
    byId.weapons.state = "on";
  });
  profiles[4].snapshot = makePreset((list) => {
    for (const a of list) {
      if (a.tab === "VISION" && a.state !== "locked") {
        a.state = "off";
        a.expanded = false;
      }
    }
  });

  const stage = $("#stage");
  const consoleEl = $("#console");
  const closedScreen = $("#closed-screen");
  const tabsEl = $("#tabs");
  const cardsEl = $("#cards");
  const sectionTitleText = $("#section-title-text");
  const typeCaret = $("#type-caret");
  const sectionMeta = $("#section-meta");
  const searchInput = $("#search-input");
  const searchWrap = $(".search-wrap");
  const searchCursor = $("#search-cursor");
  const searchMeasure = $("#search-measure");
  const budgetBlocks = $("#budget-blocks");
  const budgetCount = $("#budget-count");
  const budgetSection = $("#budget-section");
  const budgetWarning = $("#budget-warning");
  const profilesEl = $("#profiles");
  const activeModulesEl = $("#active-modules");
  const activeModuleCount = $("#active-module-count");
  const closedTitleEl = $("#closed-title");
  const eventTicker = $("#event-ticker");
  const tooltip = $("#tooltip");
  const tooltipTitle = $("#tooltip-title");
  const tooltipBody = $("#tooltip-body");

  const esc = (s) => String(s)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");

  function fitStage() {
    const scale = Math.min(window.innerWidth / 1280, window.innerHeight / 720);
    const left = (window.innerWidth - 1280 * scale) / 2;
    const top = (window.innerHeight - 720 * scale) / 2;
    stage.style.left = `${left}px`;
    stage.style.top = `${top}px`;
    stage.style.transform = `scale(${scale})`;
    updateSearchCursor();
    if (tooltipAbilityId) hideTooltip();
  }

  function stagePoint(clientX, clientY) {
    const r = stage.getBoundingClientRect();
    const scale = r.width / 1280 || 1;
    return { x: (clientX - r.left) / scale, y: (clientY - r.top) / scale };
  }

  function visibleAbilities() {
    const q = searchQuery.trim().toLowerCase();
    return abilities.filter((a) => {
      if (a.tab !== activeTab) return false;
      if (!q) return true;
      return a.name.toLowerCase().includes(q) || a.desc.toLowerCase().includes(q);
    });
  }

  function countActive(list) {
    return list.filter((a) => a.state === "on" || a.state === "cooldown").length;
  }

  function budgetUsed() {
    return abilities.reduce((sum, a) => {
      if (a.state === "on" || a.state === "cooldown") return sum + a.cost;
      return sum;
    }, 0);
  }

  function renderTabs() {
    tabsEl.innerHTML = TABS.map((t) =>
      `<button type="button" class="tab${t.id === activeTab ? " active" : ""}" role="tab" aria-selected="${t.id === activeTab}" data-tab="${t.id}"><span class="num">${t.num}</span><span>${t.label}</span></button>`
    ).join("");
  }

  function renderTicker() {
    const segment = logEntries.map((line) =>
      `<span class="prompt">&gt;</span> ${esc(line)}`
    ).join("  ·  ");
    eventTicker.innerHTML = `<span class="ticker-seg">${segment}  ·  </span><span class="ticker-seg">${segment}  ·  </span>`;
  }

  function renderProfiles() {
    profilesEl.innerHTML = profiles.map((p, i) => {
      const active = i === activeProfile;
      const modified = active && profileDirty;
      const tag = modified ? "MODIFIED" : (active ? "LOADED" : "SAVED");
      return `<button type="button" class="profile-row${active ? " active" : ""}${modified ? " modified" : ""}" data-profile="${i}" aria-pressed="${active}"><span class="p-name">${p.name}</span><span class="p-tag">${tag}</span></button>`;
    }).join("");
  }

  function renderActiveModules() {
    if (!activeModulesEl) return;
    const active = abilities.filter((a) => a.state === "on" || a.state === "cooldown");
    if (activeModuleCount) activeModuleCount.textContent = `${active.length} ACTIVE`;
    if (!active.length) {
      activeModulesEl.innerHTML = `<li><span class="tm-name">NO MODULES ENABLED</span><span class="tm-state">[ OFF ]</span></li>`;
      return;
    }
    activeModulesEl.innerHTML = active.slice(0, 6).map((a) => {
      const cool = a.state === "cooldown";
      return `<li><span class="tm-name">${esc(a.name)}</span><span class="tm-state ${cool ? "cool" : "on"}">${cool ? "[ WAIT ]" : "[ ON ]"}</span></li>`;
    }).join("");
  }

  function renderBudget() {
    const used = budgetUsed();
    const filled = Math.min(MAX_BUDGET, Math.max(0, used));
    const empty = MAX_BUDGET - filled;
    budgetBlocks.innerHTML = `<span class="filled">${"█".repeat(filled)}</span><span class="empty">${"░".repeat(empty)}</span>`;
    budgetCount.textContent = `${used}/${MAX_BUDGET}`;
    budgetBlocks.setAttribute("aria-label", `${used} of ${MAX_BUDGET} cheat points used`);
  }

  function optionRange(ability) {
    return RANGE_LIMITS[ability.name] || RANGE_LIMITS.DEFAULT;
  }

  function cardMarkup(a, visibleIndex) {
    const isOn = a.state === "on";
    const isCool = a.state === "cooldown";
    const isLocked = a.state === "locked";
    const expanded = !!a.expanded && !isLocked;
    const classes = ["card"];
    if (isOn) classes.push("on");
    if (isCool) classes.push("cooldown");
    if (isLocked) classes.push("locked");
    if (expanded) classes.push("expanded");

    const badges = [];
    if (isLocked) badges.push(`<span class="badge locked">[LOCKED]</span>`);
    if (isCool) badges.push(`<span class="badge cool">[ COOLDOWN ]</span>`);

    const toggleText = (isOn || isCool) ? "[ ON ]" : "[OFF]";
    const toggleClass = isCool ? "toggle cooling" : (isOn ? "toggle on" : "toggle");
    const toggleDisabled = isLocked || isCool;
    const coolTitle = `Cooling down — ${a.cooldownLeft}s remaining`;
    const toggleAttrs = toggleDisabled
      ? `aria-disabled="true" ${isCool ? `title="${coolTitle}"` : `title="Locked — ${esc(a.reason)}"`}`
      : `aria-pressed="${isOn}"`;

    const overheadLabel = isCool ? `${String(a.cooldownLeft).padStart(2, "0")}s` : (a.overhead || a.cooldown || "0.0ms");
    const cooldownValueClass = isCool ? "v amber" : "v";
    const cdTotal = parseInt(a.cooldown, 10) || 12;
    const cdLeft = isCool ? Math.max(0, Math.min(a.cooldownLeft, cdTotal)) : 0;
    const cdWidth = isCool ? Math.round((1 - cdLeft / cdTotal) * 100) : 0;

    let lockMarkup = "";
    if (isLocked) {
      lockMarkup = `<div class="lock-reason"><span class="reason-key">[!]</span>${esc(a.reason)}</div>`;
    }

    let cooldownMarkup = "";
    if (isCool) {
      cooldownMarkup = `<div class="cd-line"><span>COOLDOWN ${String(a.cooldownLeft).padStart(2, "0")}s</span><span class="cd-track" aria-hidden="true"><span style="width:${cdWidth}%"></span></span></div>`;
    }

    let metaRight = "";
    if (!isLocked && a.options) {
      metaRight = `<button type="button" class="expand-btn${expanded ? " active" : ""}" data-action="expand" aria-expanded="${expanded}" aria-label="${expanded ? "Collapse" : "Expand"} ${esc(a.name)} options">${expanded ? "−" : "+"}</button>`;
    }

    let options = "";
    if (expanded && a.options) {
      const opts = a.options;
      const lim = optionRange(a);
      const selectedColor = COLOR_CHOICES.find((c) => c.id === opts.color) || COLOR_CHOICES[0];
      const swatches = COLOR_CHOICES.map((c) =>
        `<button type="button" class="swatch${opts.color === c.id ? " selected" : ""}" data-action="color" data-color="${c.id}" aria-pressed="${opts.color === c.id}" aria-label="${c.name}"><span class="chip" style="background:${c.hex}"></span></button>`
      ).join("");
      options = `
        <div class="options-wrap open" data-options>
          <div class="options-clip">
            <div class="options-inner">
              <div class="opt-row">
                <span class="opt-label">COLOR</span>
                <span class="swatches">${swatches}</span>
                <span class="swatch-name">${selectedColor.name} ${selectedColor.hex}</span>
              </div>
              <div class="opt-row">
                <span class="opt-label">RANGE</span>
                <input class="term-range" type="range" min="${lim.min}" max="${lim.max}" step="${lim.step}" value="${opts.range}" data-action="range" aria-label="${esc(a.name)} range" aria-valuetext="${opts.range}${lim.unit}">
                <span class="opt-value" data-value="range">${opts.range}${lim.unit}</span>
              </div>
              <div class="opt-row">
                <span class="opt-label">INTENSITY</span>
                <input class="term-range" type="range" min="1" max="5" step="1" value="${opts.intensity}" data-action="intensity" aria-label="${esc(a.name)} intensity" aria-valuetext="${opts.intensity} of 5">
                <span class="opt-value" data-value="intensity">${opts.intensity}/5</span>
              </div>
            </div>
          </div>
        </div>`;
    }

    const aria = `${a.name}, ${isLocked ? "locked: " + a.reason : isCool ? "cooling down" : isOn ? "on" : "off"}, cost ${a.cost} points, overhead ${overheadLabel}`;
    return `
      <article class="${classes.join(" ")}" data-id="${a.id}" data-vi="${visibleIndex}" tabindex="0" role="group" aria-label="${esc(aria)}">
        <div class="card-head">
          <div class="card-title-group">
            <h2 class="card-name">${esc(a.name)}</h2>
            ${badges.join("")}
          </div>
          <button type="button" class="${toggleClass}" data-action="toggle" ${toggleAttrs}>${toggleText}</button>
        </div>
        <p class="card-desc">${esc(a.desc)}</p>
        ${lockMarkup}
        ${cooldownMarkup}
        <div class="card-meta">
          <span class="metric"><span class="k">COST</span><span class="v">${a.cost} PT</span></span>
          <span class="metric"><span class="k">OVERHEAD</span><span class="${cooldownValueClass}">${overheadLabel}</span></span>
          ${metaRight}
        </div>
        ${options}
      </article>`;
  }

  function renderCards() {
    const visible = visibleAbilities();
    if (kbIndex >= visible.length) kbIndex = Math.max(0, visible.length - 1);
    if (kbIndex < 0) kbIndex = 0;

    if (!visible.length) {
      cardsEl.innerHTML = `<div class="empty-state"><span class="prompt">&gt;</span> NO SIGNAL — no modules match “${esc(searchQuery)}” in ${esc(activeTab)}.</div>`;
      applyKbFocus(true);
      return;
    }

    const colA = [];
    const colB = [];
    visible.forEach((a, i) => {
      (i % 2 === 0 ? colA : colB).push(cardMarkup(a, i));
    });
    const hint = `
      <div class="counterplay-hint" aria-label="Counterplay hint">
        <div class="hint-title"><span class="prompt">&gt;</span> COUNTERPLAY</div>
        <div class="hint-body">Hover or focus any module to read <strong>what the enemy team sees</strong> when you trigger it. Locked modules stay readable and explain their restriction.</div>
      </div>`;
    cardsEl.innerHTML = `<div class="card-col">${colA.join("")}</div><div class="card-col">${colB.join("")}${hint}</div>`;
    applyKbFocus(true);
  }

  function applyKbFocus(keepSearchFocus = false) {
    $$(".card", cardsEl).forEach((el) => el.classList.remove("kb-focus"));
    const visible = visibleAbilities();
    if (!visible.length || !kbFocusVisible) return;
    const card = cardsEl.querySelector(`.card[data-vi="${kbIndex}"]`);
    if (!card) return;
    card.classList.add("kb-focus");
    if (!keepSearchFocus && document.activeElement !== searchInput) {
      card.focus({ preventScroll: true });
    }
  }

  function renderSearchDependent() {
    const visible = visibleAbilities();
    const activeCount = countActive(visible);
    sectionMeta.textContent = `${visible.length} ${visible.length === 1 ? "MODULE" : "MODULES"} · ${activeCount} ACTIVE`;
    renderCards();
  }

  function renderAll() {
    renderTabs();
    renderBudget();
    renderActiveModules();
    renderProfiles();
    renderSearchDependent();
    updateSearchCursor();
  }

  function markProfileDirty() {
    profileDirty = true;
  }

  function pushLog(text) {
    logEntries.unshift(text);
    if (logEntries.length > 7) logEntries.pop();
    renderTicker();
  }

  function flashBudgetWarning(message) {
    budgetWarning.textContent = message;
    budgetSection.classList.add("flash-warn");
    if (budgetWarnTimer) clearTimeout(budgetWarnTimer);
    budgetWarnTimer = setTimeout(() => {
      budgetWarning.textContent = "";
      budgetSection.classList.remove("flash-warn");
    }, 2200);
  }

  function toggleAbility(id) {
    const a = abilities.find((x) => x.id === id);
    if (!a) return;
    if (a.state === "locked") {
      flashBudgetWarning(`${a.name}: ${a.reason}`);
      pushLog(`${a.name} locked — ${a.reason}`);
      return;
    }
    if (a.state === "cooldown") {
      pushLog(`${a.name} cooling down — ${a.cooldownLeft}s remaining`);
      const card = cardsEl.querySelector(`.card[data-id="${id}"]`);
      if (card) {
        card.animate(
          [{ transform: "translateX(0)" }, { transform: "translateX(-2px)" }, { transform: "translateX(2px)" }, { transform: "translateX(0)" }],
          { duration: 110, easing: "steps(2, end)" }
        );
      }
      return;
    }
    if (a.state === "off") {
      const used = budgetUsed();
      if (used + a.cost > MAX_BUDGET) {
        flashBudgetWarning(`BUDGET EXCEEDED — ${a.name} costs ${a.cost} PT, ${used + a.cost}/${MAX_BUDGET}`);
        pushLog("payload budget exceeded");
        return;
      }
      a.state = "on";
      pushLog(`${a.name} enabled`);
    } else {
      a.state = "off";
      pushLog(`${a.name} disabled`);
    }
    markProfileDirty();
    renderAll();
    applyKbFocus(true);
  }

  function toggleExpand(id) {
    const a = abilities.find((x) => x.id === id);
    if (!a || a.state === "locked") return;
    a.expanded = !a.expanded;
    markProfileDirty();
    renderCards();
    applyKbFocus(true);
  }

  function setTab(tabId) {
    if (tabId === activeTab || !TABS.some((t) => t.id === tabId)) return;
    activeTab = tabId;
    searchQuery = "";
    searchInput.value = "";
    kbIndex = 0;
    renderAll();
    typeTitle(tabId);
  }

  function typeTitle(text) {
    if (typeTimer) clearInterval(typeTimer);
    sectionTitleText.textContent = "";
    typeCaret.classList.add("show");
    let i = 0;
    typeTimer = setInterval(() => {
      i += 1;
      sectionTitleText.textContent = text.slice(0, i);
      if (i >= text.length) {
        clearInterval(typeTimer);
        typeTimer = null;
        setTimeout(() => typeCaret.classList.remove("show"), 220);
      }
    }, 24);
  }

  function moveKb(delta, keepSearchFocus) {
    const visible = visibleAbilities();
    if (!visible.length) return;
    kbFocusVisible = true;
    kbIndex = (kbIndex + delta + visible.length) % visible.length;
    applyKbFocus(keepSearchFocus);
    if (keepSearchFocus) searchInput.focus({ preventScroll: true });
  }

  function updateSearchCursor() {
    const text = searchInput.value || "search_";
    searchMeasure.textContent = text;
    const width = searchMeasure.getBoundingClientRect().width;
    const scale = stage.getBoundingClientRect().width / 1280 || 1;
    searchCursor.style.left = `${width / scale + 2}px`;
  }

  function selectTabByDelta(delta) {
    const idx = TABS.findIndex((t) => t.id === activeTab);
    const next = TABS[(idx + delta + TABS.length) % TABS.length];
    setTab(next.id);
  }

  function loadProfile(index) {
    if (index < 0 || index >= profiles.length) return;
    activeProfile = index;
    abilities = clone(profiles[index].snapshot);
    searchQuery = "";
    searchInput.value = "";
    kbIndex = 0;
    profileDirty = false;
    hideTooltip();
    renderAll();
    pushLog(`${profiles[index].name} loaded`);
  }

  function saveProfile() {
    profiles[activeProfile].snapshot = clone(abilities);
    profileDirty = false;
    renderProfiles();
    pushLog(`${profiles[activeProfile].name} saved`);
    flashBudgetWarning(`${profiles[activeProfile].name} saved`);
  }

  function showTooltipForCard(card, clientX, clientY) {
    const id = card.getAttribute("data-id");
    const a = abilities.find((x) => x.id === id);
    if (!a) return;
    tooltipAbilityId = id;
    tooltipTitle.textContent = a.name;
    tooltipBody.textContent = a.counterplay;
    tooltip.classList.add("show");
    positionTooltip(clientX, clientY, card);
  }

  function positionTooltip(clientX, clientY, card) {
    const scale = stage.getBoundingClientRect().width / 1280 || 1;
    if (tooltip.offsetWidth === 0) return;
    const tw = 286;
    const th = tooltip.offsetHeight || 120;
    let x;
    let y;
    if (typeof clientX === "number" && typeof clientY === "number") {
      const p = stagePoint(clientX, clientY);
      x = p.x + 16;
      y = p.y + 16;
    } else {
      const r = card.getBoundingClientRect();
      const s = stage.getBoundingClientRect();
      x = (r.left - s.left) / scale + (r.width / scale) - tw - 12;
      y = (r.top - s.top) / scale + (r.height / scale) + 8;
    }
    x = Math.max(8, Math.min(1280 - tw - 8, x));
    y = Math.max(8, Math.min(720 - th - 8, y));
    tooltip.style.left = `${x}px`;
    tooltip.style.top = `${y}px`;
  }

  function hideTooltip() {
    tooltipAbilityId = null;
    tooltip.classList.remove("show");
  }

  function closeConsole(reason) {
    if (closed) return;
    closed = true;
    hideTooltip();
    consoleEl.classList.remove("opening");
    $("#closed-screen").hidden = false;
    if (closedTitleEl) {
      closedTitleEl.innerHTML = reason === "panic"
        ? `<span class="prompt">&gt;</span> PANIC // OVERLAY HIDDEN`
        : `<span class="prompt">&gt;</span> CONSOLE CLOSED`;
    }
    stage.setAttribute("aria-label", "Console closed. Press Insert or Escape to reopen.");
  }

  function openConsole() {
    if (!closed) return;
    closed = false;
    $("#closed-screen").hidden = true;
    if (closedTitleEl) closedTitleEl.innerHTML = `<span class="prompt">&gt;</span> CONSOLE CLOSED`;
    consoleEl.classList.remove("opening");
    void consoleEl.offsetWidth;
    consoleEl.classList.add("opening");
    pushLog("console reopened");
    applyKbFocus(true);
  }

  /* ---------------------------------------------------------------- events */

  tabsEl.addEventListener("click", (e) => {
    const btn = e.target.closest(".tab");
    if (btn) setTab(btn.getAttribute("data-tab"));
  });

  cardsEl.addEventListener("click", (e) => {
    const btn = e.target.closest("button");
    if (btn) {
      const card = btn.closest(".card");
      if (!card) return;
      const id = card.getAttribute("data-id");
      const action = btn.getAttribute("data-action");
      if (action === "toggle") {
        toggleAbility(id);
      } else if (action === "expand") {
        toggleExpand(id);
      } else if (action === "color") {
        const a = abilities.find((x) => x.id === id);
        if (!a) return;
        a.options.color = btn.getAttribute("data-color");
        markProfileDirty();
        const row = btn.closest(".opt-row");
        $$(".swatch", row).forEach((s) => {
          const sel = s === btn;
          s.classList.toggle("selected", sel);
          s.setAttribute("aria-pressed", sel);
        });
        const choice = COLOR_CHOICES.find((c) => c.id === a.options.color);
        const nameEl = $(".swatch-name", row);
        if (nameEl && choice) nameEl.textContent = `${choice.name} ${choice.hex}`;
        renderProfiles();
      }
      return;
    }
    const card = e.target.closest(".card");
    if (card) {
      const vi = Number(card.getAttribute("data-vi"));
      if (!Number.isNaN(vi) && vi >= 0 && vi < visibleAbilities().length) kbIndex = vi;
      kbFocusVisible = false;
      applyKbFocus(true);
    }
  });

  cardsEl.addEventListener("input", (e) => {
    const t = e.target;
    if (!t.matches || !t.matches("input.term-range")) return;
    const card = t.closest(".card");
    if (!card) return;
    const a = abilities.find((x) => x.id === card.getAttribute("data-id"));
    if (!a) return;
    const action = t.getAttribute("data-action");
    const value = Number(t.value);
    const lim = optionRange(a);
    if (action === "range") {
      a.options.range = value;
      t.setAttribute("aria-valuetext", `${value}${lim.unit}`);
      const out = card.querySelector('[data-value="range"]');
      if (out) out.textContent = `${value}${lim.unit}`;
    } else if (action === "intensity") {
      a.options.intensity = value;
      t.setAttribute("aria-valuetext", `${value} of 5`);
      const out = card.querySelector('[data-value="intensity"]');
      if (out) out.textContent = `${value}/5`;
    }
    markProfileDirty();
    renderProfiles();
  });

  // Hover tooltip
  cardsEl.addEventListener("mouseover", (e) => {
    const card = e.target.closest(".card");
    if (!card) return;
    showTooltipForCard(card, e.clientX, e.clientY);
  });
  cardsEl.addEventListener("mousemove", (e) => {
    const card = e.target.closest(".card");
    if (!card) return;
    if (tooltipAbilityId !== card.getAttribute("data-id")) {
      showTooltipForCard(card, e.clientX, e.clientY);
    } else {
      positionTooltip(e.clientX, e.clientY, card);
    }
  });
  cardsEl.addEventListener("mouseout", (e) => {
    const card = e.target.closest(".card");
    if (!card) return;
    const to = e.relatedTarget;
    if (to && card.contains(to)) return;
    hideTooltip();
  });
  cardsEl.addEventListener("focusin", (e) => {
    const card = e.target.closest(".card");
    if (card) showTooltipForCard(card);
  });
  cardsEl.addEventListener("focusout", (e) => {
    const card = e.target.closest(".card");
    if (!card) return;
    const to = e.relatedTarget;
    if (to && card.contains(to)) return;
    hideTooltip();
  });

  profilesEl.addEventListener("click", (e) => {
    const row = e.target.closest(".profile-row");
    if (row) loadProfile(Number(row.getAttribute("data-profile")));
  });
  $("#profile-save").addEventListener("click", saveProfile);
  $("#profile-load").addEventListener("click", () => loadProfile(activeProfile));
  $("#close-console").addEventListener("click", () => closeConsole());
  closedScreen.addEventListener("click", openConsole);

  searchInput.addEventListener("input", () => {
    searchQuery = searchInput.value;
    kbIndex = 0;
    updateSearchCursor();
    renderSearchDependent();
  });
  searchInput.addEventListener("keydown", (e) => {
    if (e.key === "ArrowDown") {
      e.preventDefault();
      moveKb(1, true);
    } else if (e.key === "ArrowUp") {
      e.preventDefault();
      moveKb(-1, true);
    } else if (e.key === "Enter") {
      e.preventDefault();
      const visible = visibleAbilities();
      if (visible[kbIndex]) toggleAbility(visible[kbIndex].id);
    } else if (e.key === "Escape") {
      e.preventDefault();
      if (searchInput.value) {
        searchInput.value = "";
        searchQuery = "";
        kbIndex = 0;
        updateSearchCursor();
        renderSearchDependent();
      } else {
        closeConsole();
      }
    }
  });
  searchInput.addEventListener("focus", updateSearchCursor);
  searchInput.addEventListener("blur", () => setTimeout(updateSearchCursor, 0));

  // Global keyboard controls
  window.addEventListener("keydown", (e) => {
    const target = e.target;
    const inSearch = target === searchInput;
    const isRange = target && target.matches && target.matches("input[type=range]");
    const isButton = target && target.closest && target.closest("button");
    const key = e.key;

    if (closed) {
      if (key === "Insert" || key === "Escape" || key === "Enter" || key === " ") {
        e.preventDefault();
        openConsole();
      }
      return;
    }

    // INSERT toggles the console (CS2 cheat menu keybind).
    if (key === "Insert") {
      e.preventDefault();
      closeConsole();
      return;
    }
    if (key === "End") {
      e.preventDefault();
      closeConsole("panic");
      return;
    }
    if (key === "Escape") {
      if (inSearch) return; // handled by search keydown
      e.preventDefault();
      if (isRange || isButton) target.blur();
      closeConsole();
      return;
    }
    if (inSearch) return; // search keydown handles arrows/enter/escape

    if (key === "/" && !isRange) {
      e.preventDefault();
      searchInput.focus();
      return;
    }
    if (key === "F6") {
      e.preventDefault();
      const focusables = $$("button, input, [tabindex='0']", consoleEl).filter((el) => !el.disabled && el.offsetParent !== null);
      if (!focusables.length) return;
      const idx = focusables.indexOf(document.activeElement);
      focusables[(idx + 1) % focusables.length].focus();
      return;
    }
    if (isRange) return; // arrow keys adjust the slider natively

    if (key === "ArrowDown") {
      e.preventDefault();
      moveKb(1, false);
      return;
    }
    if (key === "ArrowUp") {
      e.preventDefault();
      moveKb(-1, false);
      return;
    }
    if (key === "ArrowRight") {
      e.preventDefault();
      selectTabByDelta(1);
      return;
    }
    if (key === "ArrowLeft") {
      e.preventDefault();
      selectTabByDelta(-1);
      return;
    }
    if (key === "Enter" || key === " ") {
      if (isButton) return; // native button activation
      e.preventDefault();
      const visible = visibleAbilities();
      if (visible[kbIndex]) toggleAbility(visible[kbIndex].id);
      return;
    }
    if (key === "+" || key === "=") {
      e.preventDefault();
      const visible = visibleAbilities();
      if (visible[kbIndex]) toggleExpand(visible[kbIndex].id);
      return;
    }
    if (key === "-" || key === "_") {
      e.preventDefault();
      const visible = visibleAbilities();
      const a = visible[kbIndex];
      if (a && a.expanded) toggleExpand(a.id);
      return;
    }
    if (key >= "1" && key <= "5" && !e.ctrlKey && !e.altKey && !e.metaKey) {
      e.preventDefault();
      loadProfile(Number(key) - 1);
      return;
    }
    if ((key === "s" || key === "S") && !e.ctrlKey && !e.altKey && !e.metaKey) {
      e.preventDefault();
      saveProfile();
      return;
    }
    if ((key === "l" || key === "L") && !e.ctrlKey && !e.altKey && !e.metaKey) {
      e.preventDefault();
      loadProfile(activeProfile);
      return;
    }
  });

  window.addEventListener("resize", fitStage);

  // Gamepad support (standard mapping)
  const prevPad = {};
  function pollGamepad() {
    if (!navigator.getGamepads) return;
    const pads = navigator.getGamepads();
    let pad = null;
    for (const p of pads) {
      if (p && p.connected) { pad = p; break; }
    }
    if (!pad) return;
    const pressed = (i) => !!(pad.buttons[i] && pad.buttons[i].pressed);
    const edge = (i) => pressed(i) && !prevPad[i];
    if (closed) {
      if (edge(0) || edge(9)) openConsole();
    } else {
      if (edge(1)) closeConsole();
      else if (edge(9)) closeConsole();
      else if (edge(0)) {
        const visible = visibleAbilities();
        if (visible[kbIndex]) toggleAbility(visible[kbIndex].id);
      } else if (edge(2)) {
        const visible = visibleAbilities();
        if (visible[kbIndex]) toggleExpand(visible[kbIndex].id);
      } else if (edge(12)) moveKb(-1, false);
      else if (edge(13)) moveKb(1, false);
      else if (edge(14) || edge(4)) selectTabByDelta(-1);
      else if (edge(15) || edge(5)) selectTabByDelta(1);
      else if (edge(3)) loadProfile(activeProfile);
    }
    for (let i = 0; i < pad.buttons.length; i += 1) prevPad[i] = pressed(i);
  }
  setInterval(pollGamepad, 50);

  /* ---------------------------------------------------------------- startup */

  renderTicker();
  renderAll();
  sectionTitleText.textContent = activeTab;
  fitStage();
  requestAnimationFrame(fitStage);
  if (document.fonts && document.fonts.ready) {
    document.fonts.ready.then(() => {
      updateSearchCursor();
      fitStage();
    });
  }
  consoleEl.addEventListener("animationend", (e) => {
    if (e.animationName === "console-open") consoleEl.classList.remove("opening");
  });
})();
