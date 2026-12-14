(() => {
  const {
    DetxDocument,
    parseTimecode,
    formatTimecode,
    timecodeToMs,
    msToTimecode,
    formatMsAsTimecode,
    DEFAULT_ROLE_COLORS
  } = window.RythmoDetx;

  // 1. Mobile Gate Check
  function checkMobileGate() {
    const ua = navigator.userAgent || "";
    const isMobileUa = /Android|webOS|iPhone|iPad|iPod|BlackBerry|IEMobile|Opera Mini/i.test(ua);
    const isSmall = window.innerWidth <= 960;
    if (isMobileUa || isSmall) {
      document.body.classList.add("is-mobile-device");
    } else {
      document.body.classList.remove("is-mobile-device");
    }
  }
  checkMobileGate();
  window.addEventListener("resize", checkMobileGate);

  // DOM Elements
  const dropzoneHome = document.getElementById("dropzone-home");
  const studioEditor = document.getElementById("studio-editor");
  const videoDropZone = document.getElementById("video-drop-zone");
  const pickVideoBtn = document.getElementById("pick-video-btn");
  const pickDetxHomeBtn = document.getElementById("pick-detx-home-btn");
  const videoFileInput = document.getElementById("video-file-input");
  const detxFileInput = document.getElementById("detx-file-input");

  const btnHome = document.getElementById("btn-home");
  const docTitleEl = document.getElementById("doc-title");
  const fpsBadge = document.getElementById("fps-badge");
  const menuUndo = document.getElementById("menu-undo");
  const menuRedo = document.getElementById("menu-redo");
  const btnRoles = document.getElementById("btn-roles");
  const btnFullscreen = document.getElementById("btn-fullscreen");
  const btnExportVideo = document.getElementById("btn-export-video");

  const linesCountBadge = document.getElementById("lines-count-badge");
  const linesSearch = document.getElementById("lines-search");
  const btnAddLine = document.getElementById("btn-add-line");
  const emptyRolesBtn = document.getElementById("empty-roles-btn");
  const emptyAddLineBtn = document.getElementById("empty-add-line-btn");
  const linesEmptyState = document.getElementById("lines-empty-state");
  const linesTable = document.getElementById("lines-table");
  const linesTbody = document.getElementById("lines-tbody");

  const videoStage = document.getElementById("video-stage");
  const videoEl = document.getElementById("video-player");
  const videoDropOverlay = document.getElementById("video-drop-overlay");
  const btnPrevFrame = document.getElementById("btn-prev-frame");
  const btnPlay = document.getElementById("btn-play");
  const iconPlay = document.getElementById("icon-play");
  const iconPause = document.getElementById("icon-pause");
  const btnNextFrame = document.getElementById("btn-next-frame");
  const seekSlider = document.getElementById("seek-slider");
  const timecodeReadout = document.getElementById("timecode-readout");
  const btnMute = document.getElementById("btn-mute");
  const iconVol = document.getElementById("icon-vol");
  const iconMuted = document.getElementById("icon-muted");
  const volumeSlider = document.getElementById("volume-slider");
  const btnChangeVideo = document.getElementById("btn-change-video");

  const trackPills = Array.from(document.querySelectorAll(".track-pill"));
  const btnSplit = document.getElementById("btn-split");
  const btnShot = document.getElementById("btn-shot");
  const btnDelete = document.getElementById("btn-delete");
  const btnFont = document.getElementById("btn-font");
  const btnZoomOut = document.getElementById("btn-zoom-out");
  const btnZoomReset = document.getElementById("btn-zoom-reset");
  const btnZoomIn = document.getElementById("btn-zoom-in");
  const timelineCanvas = document.getElementById("timeline-canvas");
  const timelineWrap = document.getElementById("timeline-canvas-wrap");

  const statusText = document.getElementById("status-text");
  const statusMeta = document.getElementById("status-meta");

  const fsOverlay = document.getElementById("fullscreen-overlay");
  const fsVideoSlot = document.getElementById("fs-video-slot");
  const fsTimelineSlot = document.getElementById("fs-timeline-slot");
  const btnExitFs = document.getElementById("btn-exit-fs");

  const contextMenu = document.getElementById("context-menu");
  const modalBackdrop = document.getElementById("modal-backdrop");
  const modalTitle = document.getElementById("modal-title");
  const modalBody = document.getElementById("modal-body");
  const modalFooter = document.getElementById("modal-footer");
  const modalClose = document.getElementById("modal-close");

  // Application State
  let doc = new DetxDocument(25);
  let docTitle = "Sans titre.detx";
  let dirty = false;
  let videoUrl = null;
  let videoFileName = "";
  let durationMs = 0;
  let currentMs = 0;
  let activeTrack = 0;
  let selectedLine = -1;
  let isFullscreen = false;
  let rafId = null;

  let undoStack = [];
  let redoStack = [];
  let currentSnapshot = doc.toXml();
  let resizeSnapshot = null;

  // Restore volume
  const savedVol = parseInt(localStorage.getItem("rythmo_demo_vol") || "100", 10);
  const clampedVol = Number.isFinite(savedVol) ? Math.max(0, Math.min(100, savedVol)) : 100;
  volumeSlider.value = String(clampedVol);
  videoEl.volume = clampedVol / 100;

  function setStatus(msg) {
    statusText.textContent = msg;
  }

  function updateMeta() {
    docTitleEl.textContent = dirty ? `${docTitle} *` : docTitle;
    fpsBadge.textContent = `${doc.fps} i/s`;
    linesCountBadge.textContent = String(doc.lines.length);
    statusMeta.textContent = `Local · ${doc.lines.length} réplique${doc.lines.length > 1 ? "s" : ""}`;
    menuUndo.disabled = undoStack.length === 0;
    menuRedo.disabled = redoStack.length === 0;
  }

  function pushUndoSnapshot() {
    const next = doc.toXml();
    if (next === currentSnapshot) return;
    undoStack.push(currentSnapshot);
    if (undoStack.length > 60) undoStack.shift();
    redoStack = [];
    currentSnapshot = next;
    dirty = true;
    updateMeta();
  }

  function undo() {
    if (!undoStack.length) return;
    redoStack.push(currentSnapshot);
    const prevXml = undoStack.pop();
    doc = DetxDocument.fromXml(prevXml);
    currentSnapshot = prevXml;
    selectedLine = Math.min(selectedLine, doc.lines.length - 1);
    dirty = true;
    refreshAll();
    setStatus("Modification annulée");
  }

  function redo() {
    if (!redoStack.length) return;
    undoStack.push(currentSnapshot);
    const nextXml = redoStack.pop();
    doc = DetxDocument.fromXml(nextXml);
    currentSnapshot = nextXml;
    selectedLine = Math.min(selectedLine, doc.lines.length - 1);
    dirty = true;
    refreshAll();
    setStatus("Modification rétablie");
  }

  // Timeline Instance
  const timeline = new window.RythmoTimeline(timelineCanvas, {
    onSelectLine(lineIndex, track) {
      if (typeof track === "number" && track >= 0 && track <= 3) {
        activeTrack = track;
        updateTrackPills();
      }
      selectedLine = lineIndex;
      highlightSelectedTableRow();
    },
    onSeek(ms) {
      seekToMs(ms);
    },
    onInsertAt(track, ms) {
      insertLineAt(track, ms, true);
    },
    onTextEdit(lineIndex, firstSeg, segCount, newText) {
      doc.setSegmentText(lineIndex, firstSeg, segCount, newText);
      pushUndoSnapshot();
      refreshAll();
      setStatus("Réplique mise à jour");
    },
    onResizeTransaction(begin) {
      if (begin) {
        resizeSnapshot = currentSnapshot;
      } else {
        const after = doc.toXml();
        if (resizeSnapshot && after !== resizeSnapshot) {
          undoStack.push(resizeSnapshot);
          redoStack = [];
          currentSnapshot = after;
          dirty = true;
          updateMeta();
          refreshTable();
        }
        resizeSnapshot = null;
      }
    },
    onResizeEdge(lineIndex, signIndex, targetMs) {
      doc.setLipsyncTimecode(lineIndex, signIndex, targetMs);
      timeline.rebuildCache();
      timeline.render();
      refreshTable();
    },
    onDeleteLine(lineIndex) {
      deleteLine(lineIndex);
    },
    onSplitLine(lineIndex) {
      splitLine(lineIndex);
    },
    onZoomChange(visMs) {
      btnZoomReset.textContent = `${(visMs / 1000).toFixed(1).replace(".", ",")} s`;
    },
    onContextMenu(info) {
      showTimelineContextMenu(info);
    }
  });

  function updateTrackPills() {
    trackPills.forEach((pill) => {
      const t = parseInt(pill.dataset.track, 10);
      pill.classList.toggle("is-active", t === activeTrack);
    });
  }

  function refreshAll() {
    timeline.setDocument(doc, durationMs);
    timeline.setSelection(selectedLine, activeTrack);
    refreshTable();
    updateMeta();
    updateTrackPills();
  }

  // Table Rendering & Inline Editing
  function refreshTable() {
    const query = (linesSearch.value || "").trim().toLowerCase();
    const hasLines = doc.lines.length > 0;
    linesEmptyState.classList.toggle("is-hidden", hasLines);
    linesTable.classList.toggle("is-hidden", !hasLines);

    if (!hasLines) {
      linesTbody.innerHTML = "";
      return;
    }

    const frag = document.createDocumentFragment();
    doc.lines.forEach((line, idx) => {
      const roleName = doc.getRoleName(line.roleId);
      const roleColor = doc.getRoleColor(line.roleId);
      const text = line.text || "";
      if (query && !text.toLowerCase().includes(query) && !roleName.toLowerCase().includes(query)) {
        return;
      }

      const bounds = doc.lineBoundsMs(line);
      const inTc = formatTimecode(doc.timecodeForPosition(bounds.startMs));
      const outTc = formatTimecode(doc.timecodeForPosition(bounds.endMs));

      const tr = document.createElement("tr");
      if (idx === selectedLine) tr.classList.add("is-selected");
      tr.dataset.index = String(idx);

      // Entrée
      const tdIn = document.createElement("td");
      tdIn.className = "tc-cell";
      tdIn.textContent = inTc;
      tdIn.title = "Double-clic pour modifier le timecode d'entrée";
      tdIn.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        startTableInputEdit(tdIn, inTc, (val) => {
          const tc = parseTimecode(val);
          doc.setLipsyncTimecode(idx, 0, doc.positionForTimecode(tc));
          pushUndoSnapshot();
          refreshAll();
        });
      });

      // Sortie
      const tdOut = document.createElement("td");
      tdOut.className = "tc-cell";
      tdOut.textContent = outTc;
      tdOut.title = "Double-clic pour modifier le timecode de sortie";
      tdOut.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        const lastSign = Math.max(0, line.lipsyncs.length - 1);
        startTableInputEdit(tdOut, outTc, (val) => {
          const tc = parseTimecode(val);
          doc.setLipsyncTimecode(idx, lastSign, doc.positionForTimecode(tc));
          pushUndoSnapshot();
          refreshAll();
        });
      });

      // Rôle
      const tdRole = document.createElement("td");
      const rolePill = document.createElement("span");
      rolePill.className = "role-pill-cell";
      const dot = document.createElement("span");
      dot.className = "role-dot";
      dot.style.background = roleColor;
      const rName = document.createElement("span");
      rName.textContent = roleName;
      rolePill.append(dot, rName);
      tdRole.appendChild(rolePill);
      tdRole.title = "Double-clic pour changer le rôle";
      tdRole.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        const sel = document.createElement("select");
        sel.className = "cell-inline-select";
        doc.roles.forEach((r) => {
          const opt = document.createElement("option");
          opt.value = r.id;
          opt.textContent = r.name;
          if (r.id === line.roleId) opt.selected = true;
          sel.appendChild(opt);
        });
        tdRole.innerHTML = "";
        tdRole.appendChild(sel);
        sel.focus();
        const commit = () => {
          line.roleId = sel.value;
          pushUndoSnapshot();
          refreshAll();
        };
        sel.addEventListener("change", commit);
        sel.addEventListener("blur", () => refreshTable());
      });

      // Piste
      const tdTrack = document.createElement("td");
      tdTrack.textContent = `P${line.track + 1}`;
      tdTrack.title = "Double-clic pour changer de piste";
      tdTrack.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        const sel = document.createElement("select");
        sel.className = "cell-inline-select";
        for (let t = 0; t < 4; t++) {
          const opt = document.createElement("option");
          opt.value = String(t);
          opt.textContent = `P${t + 1}`;
          if (t === line.track) opt.selected = true;
          sel.appendChild(opt);
        }
        tdTrack.innerHTML = "";
        tdTrack.appendChild(sel);
        sel.focus();
        const commit = () => {
          line.track = parseInt(sel.value, 10) || 0;
          pushUndoSnapshot();
          refreshAll();
        };
        sel.addEventListener("change", commit);
        sel.addEventListener("blur", () => refreshTable());
      });

      // Texte
      const tdText = document.createElement("td");
      tdText.textContent = text.replace(/\n/g, " ↵ ");
      tdText.title = text || "Double-clic pour éditer le texte";
      tdText.addEventListener("dblclick", (e) => {
        e.stopPropagation();
        startTableInputEdit(tdText, text, (val) => {
          doc.setLineText(idx, val);
          pushUndoSnapshot();
          refreshAll();
        });
      });

      tr.addEventListener("click", () => {
        selectedLine = idx;
        activeTrack = line.track;
        timeline.setSelection(idx, line.track);
        updateTrackPills();
        highlightSelectedTableRow();
        seekToMs(bounds.startMs);
      });

      tr.append(tdIn, tdOut, tdRole, tdTrack, tdText);
      frag.appendChild(tr);
    });
    linesTbody.innerHTML = "";
    linesTbody.appendChild(frag);
  }

  function startTableInputEdit(td, initialVal, onCommit) {
    const input = document.createElement("input");
    input.type = "text";
    input.className = "cell-inline-input";
    input.value = initialVal;
    td.innerHTML = "";
    td.appendChild(input);
    input.focus();
    input.select();

    let done = false;
    const finish = (save) => {
      if (done) return;
      done = true;
      if (save && input.value !== initialVal) {
        onCommit(input.value);
      } else {
        refreshTable();
      }
    };
    input.addEventListener("keydown", (e) => {
      if (e.key === "Enter") { e.preventDefault(); finish(true); }
      else if (e.key === "Escape") { e.preventDefault(); finish(false); }
    });
    input.addEventListener("blur", () => finish(true));
  }

  function highlightSelectedTableRow() {
    const rows = linesTbody.querySelectorAll("tr");
    rows.forEach((tr) => {
      tr.classList.toggle("is-selected", parseInt(tr.dataset.index, 10) === selectedLine);
    });
  }

  // Video Loading & Playback
  function loadLocalVideoFile(file) {
    if (!file) return;
    if (videoUrl) URL.revokeObjectURL(videoUrl);
    videoUrl = URL.createObjectURL(file);
    videoFileName = file.name;
    const baseName = file.name.replace(/\.[^.]+$/, "");
    if (docTitle === "Sans titre.detx" || !dirty) {
      docTitle = `${baseName}.detx`;
    }

    videoEl.src = videoUrl;
    videoEl.load();

    dropzoneHome.classList.add("is-hidden");
    studioEditor.classList.remove("is-hidden");

    requestAnimationFrame(() => {
      timeline.resize();
      refreshAll();
      timelineCanvas.focus();
    });
    setStatus(`Vidéo chargée localement : ${file.name}`);
  }

  function loadDetxFile(file) {
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      try {
        doc = DetxDocument.fromXml(String(reader.result || ""));
        docTitle = file.name;
        undoStack = [];
        redoStack = [];
        currentSnapshot = doc.toXml();
        dirty = false;
        selectedLine = doc.lines.length > 0 ? 0 : -1;
        dropzoneHome.classList.add("is-hidden");
        studioEditor.classList.remove("is-hidden");
        requestAnimationFrame(() => {
          timeline.resize();
          refreshAll();
        });
        setStatus(`Document DetX ouvert : ${file.name}`);
      } catch (err) {
        alert(`Impossible de lire le fichier .detx : ${err.message}`);
      }
    };
    reader.readAsText(file);
  }

  function seekToMs(ms) {
    const clamped = durationMs > 0 ? Math.max(0, Math.min(durationMs, ms)) : Math.max(0, ms);
    currentMs = clamped;
    if (videoEl.src && Number.isFinite(videoEl.duration)) {
      videoEl.currentTime = clamped / 1000;
    }
    timeline.setPlayhead(clamped);
    updateTimecodeUI(clamped);
  }

  function updateTimecodeUI(ms) {
    timecodeReadout.textContent = formatTimecode(doc.timecodeForPosition(ms));
    if (durationMs > 0) {
      seekSlider.value = String(Math.round((ms / durationMs) * 1000));
    }
  }

  function togglePlayPause() {
    if (!videoEl.src) return;
    if (videoEl.paused) {
      videoEl.play().catch(() => {});
    } else {
      videoEl.pause();
    }
  }

  function startRafLoop() {
    if (rafId) cancelAnimationFrame(rafId);
    const tick = () => {
      if (!videoEl.paused && !videoEl.ended) {
        currentMs = Math.round(videoEl.currentTime * 1000);
        timeline.setPlayhead(currentMs);
        updateTimecodeUI(currentMs);
        rafId = requestAnimationFrame(tick);
      } else {
        rafId = null;
      }
    };
    rafId = requestAnimationFrame(tick);
  }

  videoEl.addEventListener("loadedmetadata", () => {
    durationMs = Math.round((videoEl.duration || 0) * 1000);
    timeline.setDurationMs(durationMs);
    seekToMs(0);
    setStatus(`Prêt · ${videoFileName} (${formatMsAsTimecode(durationMs, doc.fps)})`);
  });

  videoEl.addEventListener("play", () => {
    iconPlay.classList.add("is-hidden");
    iconPause.classList.remove("is-hidden");
    startRafLoop();
  });

  videoEl.addEventListener("pause", () => {
    iconPlay.classList.remove("is-hidden");
    iconPause.classList.add("is-hidden");
    if (rafId) {
      cancelAnimationFrame(rafId);
      rafId = null;
    }
    currentMs = Math.round((videoEl.currentTime || 0) * 1000);
    timeline.setPlayhead(currentMs);
    updateTimecodeUI(currentMs);
  });

  videoEl.addEventListener("ended", () => {
    iconPlay.classList.remove("is-hidden");
    iconPause.classList.add("is-hidden");
  });

  // Document Operations
  function insertLineAt(track, ms, startInlineEdit = true) {
    const roleId = doc.roles[0] ? doc.roles[0].id : "";
    const endMs = durationMs > 0 ? Math.min(durationMs, ms + 2000) : ms + 2000;
    const idx = doc.addLine(roleId, track, ms, endMs, "");
    selectedLine = idx;
    activeTrack = track;
    pushUndoSnapshot();
    refreshAll();
    if (startInlineEdit) {
      timeline.beginInlineEdit(idx, 0);
    }
    setStatus(`Réplique ajoutée sur la Piste ${track + 1}`);
  }

  function deleteLine(index) {
    if (index < 0 || index >= doc.lines.length) return;
    doc.removeLine(index);
    selectedLine = Math.min(index, doc.lines.length - 1);
    pushUndoSnapshot();
    refreshAll();
    setStatus("Réplique supprimée");
  }

  function splitLine(index) {
    if (index < 0 || index >= doc.lines.length) return;
    const ok = doc.splitLineAt(index, currentMs);
    if (!ok) {
      setStatus("Placez le curseur rouge à l'intérieur de la réplique pour la scinder");
      return;
    }
    pushUndoSnapshot();
    refreshAll();
    setStatus("Réplique scindée au curseur");
  }

  function addShotAtCursor() {
    if (doc.addShotMarker(currentMs)) {
      pushUndoSnapshot();
      refreshAll();
      setStatus(`Changement de plan ajouté à ${formatTimecode(doc.timecodeForPosition(currentMs))}`);
    } else {
      setStatus("Un changement de plan existe déjà à cet emplacement");
    }
  }

  function downloadDetx() {
    const xml = doc.toXml();
    const blob = new Blob([xml], { type: "application/xml;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = docTitle.endsWith(".detx") ? docTitle : `${docTitle}.detx`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
    dirty = false;
    updateMeta();
    setStatus(`Fichier ${a.download} enregistré`);
  }

  // Dropzone Home Events
  videoDropZone.addEventListener("click", (e) => {
    if (e.target.closest("#pick-detx-home-btn")) return;
    videoFileInput.click();
  });
  videoDropZone.addEventListener("keydown", (e) => {
    if (e.key === "Enter" || e.key === " ") {
      e.preventDefault();
      videoFileInput.click();
    }
  });
  pickDetxHomeBtn.addEventListener("click", (e) => {
    e.stopPropagation();
    detxFileInput.click();
  });

  videoFileInput.addEventListener("change", () => {
    if (videoFileInput.files && videoFileInput.files[0]) {
      loadLocalVideoFile(videoFileInput.files[0]);
      videoFileInput.value = "";
    }
  });
  detxFileInput.addEventListener("change", () => {
    if (detxFileInput.files && detxFileInput.files[0]) {
      loadDetxFile(detxFileInput.files[0]);
      detxFileInput.value = "";
    }
  });

  function handleDroppedFiles(files) {
    if (!files || !files.length) return;
    for (const f of files) {
      const name = f.name.toLowerCase();
      if (name.endsWith(".detx") || name.endsWith(".xml")) {
        loadDetxFile(f);
      } else if (f.type.startsWith("video/") || /\.(mp4|mov|webm|mkv|m4v|avi)$/i.test(name)) {
        loadLocalVideoFile(f);
      }
    }
  }

  ["dragenter", "dragover"].forEach((ev) => {
    videoDropZone.addEventListener(ev, (e) => {
      e.preventDefault();
      videoDropZone.classList.add("is-dragover");
    });
    videoStage.addEventListener(ev, (e) => {
      e.preventDefault();
      videoDropOverlay.classList.remove("is-hidden");
    });
  });
  ["dragleave", "drop"].forEach((ev) => {
    videoDropZone.addEventListener(ev, (e) => {
      e.preventDefault();
      videoDropZone.classList.remove("is-dragover");
    });
    videoStage.addEventListener(ev, (e) => {
      e.preventDefault();
      videoDropOverlay.classList.add("is-hidden");
    });
  });
  videoDropZone.addEventListener("drop", (e) => handleDroppedFiles(e.dataTransfer.files));
  videoStage.addEventListener("drop", (e) => handleDroppedFiles(e.dataTransfer.files));

  // Header & Strip Button Wiring
  btnHome.addEventListener("click", () => {
    if (!videoEl.paused) videoEl.pause();
    studioEditor.classList.add("is-hidden");
    dropzoneHome.classList.remove("is-hidden");
  });
  btnChangeVideo.addEventListener("click", () => videoFileInput.click());

  btnPlay.addEventListener("click", togglePlayPause);
  btnPrevFrame.addEventListener("click", () => timeline.stepFrame(-1));
  btnNextFrame.addEventListener("click", () => timeline.stepFrame(1));
  seekSlider.addEventListener("input", () => {
    if (durationMs > 0) {
      seekToMs(Math.round((parseInt(seekSlider.value, 10) / 1000) * durationMs));
    }
  });
  volumeSlider.addEventListener("input", () => {
    const v = parseInt(volumeSlider.value, 10);
    videoEl.volume = v / 100;
    videoEl.muted = v === 0;
    localStorage.setItem("rythmo_demo_vol", String(v));
    iconVol.classList.toggle("is-hidden", videoEl.muted);
    iconMuted.classList.toggle("is-hidden", !videoEl.muted);
  });
  btnMute.addEventListener("click", () => {
    videoEl.muted = !videoEl.muted;
    iconVol.classList.toggle("is-hidden", videoEl.muted);
    iconMuted.classList.toggle("is-hidden", !videoEl.muted);
  });

  trackPills.forEach((pill) => {
    pill.addEventListener("click", () => {
      activeTrack = parseInt(pill.dataset.track, 10) || 0;
      timeline.setSelection(selectedLine, activeTrack);
      updateTrackPills();
      setStatus(`Piste ${activeTrack + 1} active`);
    });
  });

  btnAddLine.addEventListener("click", () => insertLineAt(activeTrack, currentMs, true));
  emptyAddLineBtn.addEventListener("click", () => insertLineAt(activeTrack, currentMs, true));
  btnSplit.addEventListener("click", () => splitLine(selectedLine));
  btnShot.addEventListener("click", addShotAtCursor);
  btnDelete.addEventListener("click", () => deleteLine(selectedLine));
  btnZoomOut.addEventListener("click", () => timeline.zoomOut());
  btnZoomIn.addEventListener("click", () => timeline.zoomIn());
  btnZoomReset.addEventListener("click", () => timeline.resetZoom());
  linesSearch.addEventListener("input", refreshTable);

  // Fullscreen (F11)
  function toggleFullscreen() {
    isFullscreen = !isFullscreen;
    if (isFullscreen) {
      fsVideoSlot.appendChild(videoEl);
      fsTimelineSlot.appendChild(timelineWrap);
      fsOverlay.classList.remove("is-hidden");
      timeline.setCleanPresentation(true);
      if (document.documentElement.requestFullscreen) {
        document.documentElement.requestFullscreen().catch(() => {});
      }
    } else {
      videoStage.insertBefore(videoEl, videoDropOverlay);
      document.getElementById("timeline-pane").appendChild(timelineWrap);
      fsOverlay.classList.add("is-hidden");
      timeline.setCleanPresentation(false);
      if (document.fullscreenElement && document.exitFullscreen) {
        document.exitFullscreen().catch(() => {});
      }
    }
    requestAnimationFrame(() => timeline.resize());
  }

  btnFullscreen.addEventListener("click", toggleFullscreen);
  btnExitFs.addEventListener("click", () => {
    if (isFullscreen) toggleFullscreen();
  });

  // Context Menu
  function hideContextMenu() {
    contextMenu.classList.add("is-hidden");
  }
  window.addEventListener("click", hideContextMenu);

  function showTimelineContextMenu(info) {
    contextMenu.innerHTML = "";
    const addItem = (label, shortcut, handler, danger = false) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = `ctx-item${danger ? " is-danger" : ""}`;
      btn.innerHTML = `<span>${label}</span>${shortcut ? `<span class="ctx-shortcut">${shortcut}</span>` : ""}`;
      btn.addEventListener("click", () => {
        hideContextMenu();
        handler();
      });
      contextMenu.appendChild(btn);
    };
    const addSep = () => {
      const sep = document.createElement("div");
      sep.className = "ctx-sep";
      contextMenu.appendChild(sep);
    };

    if (info.hit) {
      selectedLine = info.hit.lineIndex;
      activeTrack = info.hit.track;
      timeline.setSelection(selectedLine, activeTrack);
      highlightSelectedTableRow();

      addItem("Éditer le texte", "F2", () => timeline.beginInlineEdit(info.hit.lineIndex, info.hit.cueIndex));
      addItem("Scinder au curseur", "Ctrl+K", () => splitLine(info.hit.lineIndex));
      addSep();
      doc.roles.forEach((r) => {
        addItem(`Rôle : ${r.name}`, "", () => {
          doc.lines[info.hit.lineIndex].roleId = r.id;
          pushUndoSnapshot();
          refreshAll();
        });
      });
      addSep();
      addItem("Supprimer la réplique", "Suppr", () => deleteLine(info.hit.lineIndex), true);
    } else {
      addItem(`Insérer une réplique (Piste ${info.track + 1})`, "Entrée", () => insertLineAt(info.track, info.atMs, true));
      addItem("Ajouter un changement de plan", "Ctrl+M", () => {
        if (doc.addShotMarker(info.atMs)) {
          pushUndoSnapshot();
          refreshAll();
        }
      });
      if (info.marker) {
        addSep();
        addItem("Supprimer le changement de plan", "", () => {
          doc.removeMarker(info.marker.markerIndex);
          pushUndoSnapshot();
          refreshAll();
        }, true);
      }
    }

    contextMenu.style.left = `${Math.min(window.innerWidth - 230, info.clientX)}px`;
    contextMenu.style.top = `${Math.min(window.innerHeight - 220, info.clientY)}px`;
    contextMenu.classList.remove("is-hidden");
  }

  // Modal Helper
  function openModal(title, bodyBuilder, footerButtons = []) {
    modalTitle.textContent = title;
    modalBody.innerHTML = "";
    modalFooter.innerHTML = "";
    bodyBuilder(modalBody);
    footerButtons.forEach((b) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = b.primary ? "btn btn-primary" : "btn btn-ghost";
      btn.textContent = b.label;
      btn.addEventListener("click", () => b.onClick(closeModal));
      modalFooter.appendChild(btn);
    });
    modalBackdrop.classList.remove("is-hidden");
  }

  function closeModal() {
    modalBackdrop.classList.add("is-hidden");
  }
  modalClose.addEventListener("click", closeModal);
  modalBackdrop.addEventListener("click", (e) => {
    if (e.target === modalBackdrop) closeModal();
  });

  // Modals: Rôles
  function showRolesModal() {
    openModal("Distribution et rôles", (body) => {
      const list = document.createElement("div");
      list.style.display = "flex";
      list.style.flexDirection = "column";
      list.style.gap = "8px";

      const renderList = () => {
        list.innerHTML = "";
        doc.roles.forEach((role) => {
          const row = document.createElement("div");
          row.className = "role-editor-row";
          const color = document.createElement("input");
          color.type = "color";
          color.className = "role-color-picker";
          color.value = role.color || "#60A5FA";
          color.addEventListener("change", () => {
            doc.updateRole(role.id, { color: color.value });
            pushUndoSnapshot();
            refreshAll();
          });
          const nameInput = document.createElement("input");
          nameInput.type = "text";
          nameInput.className = "form-input";
          nameInput.value = role.name;
          nameInput.addEventListener("change", () => {
            doc.updateRole(role.id, { name: nameInput.value });
            pushUndoSnapshot();
            refreshAll();
          });
          const delBtn = document.createElement("button");
          delBtn.type = "button";
          delBtn.className = "btn btn-danger-ghost btn-sm";
          delBtn.textContent = "Supprimer";
          delBtn.disabled = doc.roles.length <= 1;
          delBtn.addEventListener("click", () => {
            doc.removeRole(role.id);
            pushUndoSnapshot();
            refreshAll();
            renderList();
          });
          row.append(color, nameInput, delBtn);
          list.appendChild(row);
        });
      };
      renderList();

      const addRow = document.createElement("div");
      addRow.className = "form-row";
      addRow.style.marginTop = "6px";
      const newName = document.createElement("input");
      newName.type = "text";
      newName.className = "form-input";
      newName.placeholder = "Nouveau personnage…";
      const addBtn = document.createElement("button");
      addBtn.type = "button";
      addBtn.className = "btn btn-primary btn-sm";
      addBtn.textContent = "+ Ajouter";
      addBtn.addEventListener("click", () => {
        if (!newName.value.trim()) return;
        doc.addRole(newName.value.trim(), DEFAULT_ROLE_COLORS[doc.roles.length % DEFAULT_ROLE_COLORS.length]);
        newName.value = "";
        pushUndoSnapshot();
        refreshAll();
        renderList();
      });
      addRow.append(newName, addBtn);
      body.append(list, addRow);
    }, [{ label: "Fermer", primary: true, onClick: (close) => close() }]);
  }
  btnRoles.addEventListener("click", showRolesModal);
  emptyRolesBtn.addEventListener("click", showRolesModal);

  // Modal: Raccourcis (identique au logiciel)
  function showShortcutsModal() {
    const items = [
      ["Lecture / Pause", "Espace"],
      ["Plein écran / Quitter le plein écran", "F11 / Échap"],
      ["Insérer une réplique à la barre rouge", "Entrée (sur la bande)"],
      ["Éditer le texte directement dans la bande", "Double-clic, clic sur sélection ou F2"],
      ["Passer à la réplique suivante / précédente en édition", "Tab / Maj + Tab"],
      ["Scinder une réplique", "Ctrl + K / Cmd + K"],
      ["Ajouter un changement de plan", "Ctrl + M / Cmd + M"],
      ["Supprimer la réplique sélectionnée", "Suppr / Retour arrière"],
      ["Réplique ou plan précédent / suivant", "← / →"],
      ["Avancer ou reculer d’une image", "Alt + ←/→ ou Maj + ←/→"],
      ["Zoomer / Dézoomer sur la bande", "Molette ou + / −"],
      ["Naviguer dans le temps", "Glissement à deux doigts ou clic sur la règle"],
      ["Annuler / Rétablir", "Ctrl + Z / Ctrl + Y"]
    ];
    openModal("Raccourcis clavier et gestes", (body) => {
      const table = document.createElement("table");
      table.className = "shortcuts-table";
      items.forEach(([act, key]) => {
        const tr = document.createElement("tr");
        tr.innerHTML = `<td>${act}</td><td>${key}</td>`;
        table.appendChild(tr);
      });
      body.appendChild(table);
    }, [{ label: "Fermer", primary: true, onClick: (close) => close() }]);
  }

  // Modal: FPS
  fpsBadge.addEventListener("click", () => {
    let chosen = doc.fps;
    openModal("Cadence timecode (FPS)", (body) => {
      const row = document.createElement("div");
      row.className = "form-row";
      row.innerHTML = `<label class="form-label">Images par seconde</label>`;
      const sel = document.createElement("select");
      sel.className = "form-select";
      [24, 25, 30, 50, 60].forEach((f) => {
        const opt = document.createElement("option");
        opt.value = String(f);
        opt.textContent = `${f} i/s`;
        if (f === doc.fps) opt.selected = true;
        sel.appendChild(opt);
      });
      sel.addEventListener("change", () => { chosen = parseInt(sel.value, 10) || 25; });
      row.appendChild(sel);
      body.appendChild(row);
    }, [
      { label: "Annuler", onClick: (c) => c() },
      {
        label: "Appliquer",
        primary: true,
        onClick: (c) => {
          doc.fps = chosen;
          pushUndoSnapshot();
          refreshAll();
          updateTimecodeUI(currentMs);
          c();
        }
      }
    ]);
  });

  // Modal: Décaler timecodes
  function showShiftTcModal() {
    let deltaFrames = 0;
    openModal("Décaler tous les timecodes", (body) => {
      const p = document.createElement("p");
      p.style.margin = "0";
      p.style.color = "#B4B4BC";
      p.textContent = `Décalage appliqué à toutes les répliques et changements de plan (en images à ${doc.fps} i/s).`;
      const row = document.createElement("div");
      row.className = "form-row";
      row.innerHTML = `<label class="form-label">Décalage (images)</label>`;
      const inp = document.createElement("input");
      inp.type = "number";
      inp.className = "form-input";
      inp.value = "0";
      inp.addEventListener("input", () => { deltaFrames = parseInt(inp.value, 10) || 0; });
      row.appendChild(inp);
      body.append(p, row);
    }, [
      { label: "Annuler", onClick: (c) => c() },
      {
        label: "Appliquer",
        primary: true,
        onClick: (c) => {
          if (deltaFrames !== 0) {
            doc.shiftAllTimecodes(deltaFrames);
            pushUndoSnapshot();
            refreshAll();
            setStatus(`Timecodes décalés de ${deltaFrames} image(s)`);
          }
          c();
        }
      }
    ]);
  }

  // Modal: Diagnostic DetX
  function showDiagModal() {
    const issues = doc.validate();
    openModal("Diagnostic du document DetX", (body) => {
      if (!issues.length) {
        const ok = document.createElement("div");
        ok.className = "diag-item";
        ok.textContent = "Aucune erreur ni avertissement détecté. Le document DetX est valide.";
        body.appendChild(ok);
      } else {
        issues.forEach((iss) => {
          const item = document.createElement("div");
          item.className = `diag-item is-${iss.severity}`;
          item.textContent = iss.message;
          body.appendChild(item);
        });
      }
    }, [{ label: "Fermer", primary: true, onClick: (c) => c() }]);
  }

  // MenuBar (QMenuBar 1:1) Wiring
  const menubarItems = Array.from(document.querySelectorAll(".menubar-item"));
  function closeAllMenus() {
    menubarItems.forEach((item) => {
      item.classList.remove("is-open");
      const dd = item.querySelector(".menubar-dropdown");
      if (dd) dd.classList.add("is-hidden");
    });
  }

  menubarItems.forEach((item) => {
    const trigger = item.querySelector(".menubar-trigger");
    const dd = item.querySelector(".menubar-dropdown");
    trigger.addEventListener("click", (e) => {
      e.stopPropagation();
      const wasOpen = item.classList.contains("is-open");
      closeAllMenus();
      if (!wasOpen) {
        item.classList.add("is-open");
        dd.classList.remove("is-hidden");
      }
    });
    trigger.addEventListener("mouseenter", () => {
      if (menubarItems.some((m) => m.classList.contains("is-open"))) {
        closeAllMenus();
        item.classList.add("is-open");
        dd.classList.remove("is-hidden");
      }
    });
  });
  window.addEventListener("click", closeAllMenus);

  document.querySelectorAll(".menubar-dropdown button[data-action]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const action = btn.dataset.action;
      closeAllMenus();
      switch (action) {
        case "home": btnHome.click(); break;
        case "new-doc":
          doc = new DetxDocument(doc.fps);
          docTitle = "Sans titre.detx";
          undoStack = [];
          redoStack = [];
          currentSnapshot = doc.toXml();
          dirty = false;
          selectedLine = -1;
          refreshAll();
          setStatus("Nouveau document DetX créé");
          break;
        case "open-detx": detxFileInput.click(); break;
        case "save-detx": downloadDetx(); break;
        case "open-video": videoFileInput.click(); break;
        case "export-video": btnExportVideo.click(); break;
        case "undo": undo(); break;
        case "redo": redo(); break;
        case "font": btnFont.click(); break;
        case "add-line": insertLineAt(activeTrack, currentMs, true); break;
        case "delete-line": deleteLine(selectedLine); break;
        case "split-line": splitLine(selectedLine); break;
        case "add-shot": addShotAtCursor(); break;
        case "roles": showRolesModal(); break;
        case "shift-tc": showShiftTcModal(); break;
        case "diag": showDiagModal(); break;
        case "fullscreen": toggleFullscreen(); break;
        case "zoom-in": timeline.zoomIn(); break;
        case "zoom-out": timeline.zoomOut(); break;
        case "zoom-reset": timeline.resetZoom(); break;
        case "shortcuts": showShortcutsModal(); break;
      }
    });
  });

  // Modal: Police d'écriture
  btnFont.addEventListener("click", () => {
    let fam = timeline.fontFamily;
    let w = timeline.fontWeight;
    openModal("Police de la bande rythmo", (body) => {
      const r1 = document.createElement("div");
      r1.className = "form-row";
      r1.innerHTML = `<label class="form-label">Famille</label>`;
      const sel1 = document.createElement("select");
      sel1.className = "form-select";
      [
        ["Montserrat (Rythmo)", '"Montserrat", sans-serif'],
        ["Système sans-serif", '-apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif'],
        ["Arial / Helvetica", "Arial, Helvetica, sans-serif"],
        ["Monospace", "ui-monospace, SFMono-Regular, Menlo, Consolas, monospace"]
      ].forEach(([lbl, val]) => {
        const opt = document.createElement("option");
        opt.value = val;
        opt.textContent = lbl;
        if (fam === val) opt.selected = true;
        sel1.appendChild(opt);
      });
      sel1.addEventListener("change", () => { fam = sel1.value; });
      r1.appendChild(sel1);

      const r2 = document.createElement("div");
      r2.className = "form-row";
      r2.innerHTML = `<label class="form-label">Graisse</label>`;
      const sel2 = document.createElement("select");
      sel2.className = "form-select";
      [["Regular (400)", "400"], ["Semi-Bold (600)", "600"], ["Bold (700)", "700"]].forEach(([lbl, val]) => {
        const opt = document.createElement("option");
        opt.value = val;
        opt.textContent = lbl;
        if (w === val) opt.selected = true;
        sel2.appendChild(opt);
      });
      sel2.addEventListener("change", () => { w = sel2.value; });
      r2.appendChild(sel2);

      body.append(r1, r2);
    }, [
      { label: "Annuler", onClick: (c) => c() },
      {
        label: "Appliquer",
        primary: true,
        onClick: (c) => {
          timeline.setFont(fam, w);
          c();
        }
      }
    ]);
  });

  // Modal: Export local (DetX + Vidéo WebM via Canvas + MediaRecorder)
  btnExportVideo.addEventListener("click", () => {
    let cancelled = false;
    let recorder = null;
    openModal("Exporter en local", (body) => {
      const info = document.createElement("p");
      info.style.margin = "0";
      info.style.color = "#B4B4BC";
      info.innerHTML = "Tout le traitement s'effectue <strong>localement sur votre machine</strong>. Vous pouvez télécharger le projet <code>.detx</code> (compatible avec Rythmo PC/Mac) ou enregistrer la vidéo avec sa bande rythmo incrustée (WebM).";

      const progressWrap = document.createElement("div");
      progressWrap.className = "is-hidden";
      progressWrap.style.display = "flex";
      progressWrap.style.flexDirection = "column";
      progressWrap.style.gap = "8px";
      const progressLabel = document.createElement("span");
      progressLabel.style.fontSize = "12px";
      progressLabel.textContent = "Préparation de l'export vidéo…";
      const track = document.createElement("div");
      track.className = "progress-track";
      const fill = document.createElement("div");
      fill.className = "progress-fill";
      track.appendChild(fill);
      progressWrap.append(progressLabel, track);

      const startVideoBtn = document.createElement("button");
      startVideoBtn.type = "button";
      startVideoBtn.className = "btn btn-primary";
      startVideoBtn.textContent = "Exporter la vidéo + bande rythmo (.webm)";
      startVideoBtn.disabled = !videoEl.src || typeof MediaRecorder === "undefined";

      startVideoBtn.addEventListener("click", async () => {
        if (!videoEl.src) return;
        startVideoBtn.disabled = true;
        progressWrap.classList.remove("is-hidden");

        const outW = 1280;
        const vidH = 720;
        const bandH = 220;
        const offscreen = document.createElement("canvas");
        offscreen.width = outW;
        offscreen.height = vidH + bandH;
        const octx = offscreen.getContext("2d");

        const stream = offscreen.captureStream(30);
        const chunks = [];
        const mime = MediaRecorder.isTypeSupported("video/webm;codecs=vp9")
          ? "video/webm;codecs=vp9"
          : "video/webm";
        recorder = new MediaRecorder(stream, { mimeType: mime, videoBitsPerSecond: 6000000 });
        recorder.ondataavailable = (ev) => { if (ev.data.size > 0) chunks.push(ev.data); };
        recorder.onstop = () => {
          if (cancelled) return;
          const blob = new Blob(chunks, { type: "video/webm" });
          const url = URL.createObjectURL(blob);
          const a = document.createElement("a");
          a.href = url;
          a.download = `${docTitle.replace(/\.detx$/i, "")}_rythmo.webm`;
          document.body.appendChild(a);
          a.click();
          a.remove();
          URL.revokeObjectURL(url);
          closeModal();
          setStatus("Export vidéo local terminé !");
        };

        videoEl.pause();
        videoEl.currentTime = 0;
        await new Promise((r) => {
          const onSeeked = () => { videoEl.removeEventListener("seeked", onSeeked); r(); };
          videoEl.addEventListener("seeked", onSeeked);
        });

        recorder.start();
        videoEl.play().catch(() => {});

        const drawFrame = () => {
          if (cancelled || videoEl.ended || videoEl.paused) {
            if (recorder && recorder.state === "recording") recorder.stop();
            return;
          }
          const ms = Math.round(videoEl.currentTime * 1000);
          timeline.setPlayhead(ms);
          octx.fillStyle = "#000000";
          octx.fillRect(0, 0, outW, vidH);
          const vw = videoEl.videoWidth || 16;
          const vh = videoEl.videoHeight || 9;
          const scale = Math.min(outW / vw, vidH / vh);
          const dw = vw * scale;
          const dh = vh * scale;
          octx.drawImage(videoEl, (outW - dw) / 2, (vidH - dh) / 2, dw, dh);
          octx.drawImage(timelineCanvas, 0, vidH, outW, bandH);

          if (durationMs > 0) {
            const pct = Math.min(100, Math.round((ms / durationMs) * 100));
            fill.style.width = `${pct}%`;
            progressLabel.textContent = `Export en cours (${pct} %) — lecture temps réel…`;
          }
          requestAnimationFrame(drawFrame);
        };
        requestAnimationFrame(drawFrame);
      });

      body.append(info, startVideoBtn, progressWrap);
    }, [
      {
        label: "Télécharger .detx",
        onClick: (c) => {
          downloadDetx();
          c();
        }
      },
      {
        label: "Fermer",
        onClick: (c) => {
          cancelled = true;
          if (recorder && recorder.state === "recording") recorder.stop();
          videoEl.pause();
          c();
        }
      }
    ]);
  });

  // Global Keyboard Shortcuts
  window.addEventListener("keydown", (e) => {
    if (document.body.classList.contains("is-mobile-device")) return;
    if (studioEditor.classList.contains("is-hidden")) return;

    const activeEl = document.activeElement;
    const isTypingInInput = activeEl && (
      activeEl.tagName === "INPUT" ||
      activeEl.tagName === "TEXTAREA" ||
      activeEl.tagName === "SELECT"
    );
    const isEditingTimeline = timeline.isEditingText();

    if (e.key === "F11") {
      e.preventDefault();
      toggleFullscreen();
      return;
    }

    if (e.key === "Escape") {
      if (!modalBackdrop.classList.contains("is-hidden")) {
        closeModal();
        return;
      }
      if (isFullscreen) {
        toggleFullscreen();
        return;
      }
    }

    if (isTypingInInput || isEditingTimeline) return;

    const ctrl = e.ctrlKey || e.metaKey;

    if (e.code === "Space") {
      e.preventDefault();
      togglePlayPause();
      return;
    }
    if (ctrl && e.key.toLowerCase() === "z" && !e.shiftKey) {
      e.preventDefault();
      undo();
      return;
    }
    if ((ctrl && e.key.toLowerCase() === "y") || (ctrl && e.shiftKey && e.key.toLowerCase() === "z")) {
      e.preventDefault();
      redo();
      return;
    }
    if (ctrl && e.key.toLowerCase() === "k") {
      e.preventDefault();
      splitLine(selectedLine);
      return;
    }
    if (ctrl && e.key.toLowerCase() === "m") {
      e.preventDefault();
      addShotAtCursor();
      return;
    }
    if (ctrl && e.shiftKey && e.key.toLowerCase() === "n") {
      e.preventDefault();
      insertLineAt(activeTrack, currentMs, true);
      return;
    }
    if (ctrl && e.key.toLowerCase() === "s") {
      e.preventDefault();
      downloadDetx();
      return;
    }
    if (ctrl && e.key.toLowerCase() === "o") {
      e.preventDefault();
      detxFileInput.click();
      return;
    }
    if (ctrl && e.key.toLowerCase() === "e") {
      e.preventDefault();
      btnExportVideo.click();
      return;
    }

    // Forward arrow / frame / delete shortcuts when focus isn't on canvas
    if (activeEl !== timelineCanvas) {
      if (!ctrl && !e.altKey && !e.shiftKey && (e.key === "ArrowLeft" || e.key === "ArrowRight")) {
        e.preventDefault();
        timeline.navigateToAdjacentCue(e.key === "ArrowRight" ? 1 : -1);
      } else if ((e.altKey || e.shiftKey) && (e.key === "ArrowLeft" || e.key === "ArrowRight")) {
        e.preventDefault();
        timeline.stepFrame(e.key === "ArrowRight" ? 1 : -1);
      } else if ((e.key === "Delete" || e.key === "Backspace") && selectedLine >= 0) {
        e.preventDefault();
        deleteLine(selectedLine);
      }
    }
  });

  // Resizable Splitters
  const hSplitter = document.getElementById("h-splitter");
  const vSplitter = document.getElementById("v-splitter");
  const cuePane = document.getElementById("cue-pane");
  const timelinePane = document.getElementById("timeline-pane");

  let dragMode = null;
  hSplitter.addEventListener("mousedown", (e) => {
    e.preventDefault();
    dragMode = "h";
    hSplitter.classList.add("is-dragging");
  });
  vSplitter.addEventListener("mousedown", (e) => {
    e.preventDefault();
    dragMode = "v";
    vSplitter.classList.add("is-dragging");
  });
  window.addEventListener("mousemove", (e) => {
    if (!dragMode) return;
    if (dragMode === "h") {
      const pct = Math.max(25, Math.min(72, (e.clientX / window.innerWidth) * 100));
      cuePane.style.width = `${pct}%`;
    } else if (dragMode === "v") {
      const h = Math.max(220, Math.min(window.innerHeight - 260, window.innerHeight - e.clientY - 26));
      timelinePane.style.height = `${h}px`;
      timeline.resize();
    }
  });
  window.addEventListener("mouseup", () => {
    if (dragMode) {
      hSplitter.classList.remove("is-dragging");
      vSplitter.classList.remove("is-dragging");
      dragMode = null;
      timeline.resize();
    }
  });

  window.addEventListener("resize", () => {
    if (!studioEditor.classList.contains("is-hidden")) {
      timeline.resize();
    }
  });
})();
