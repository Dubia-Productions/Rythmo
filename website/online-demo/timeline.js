(() => {
  const RULER_HEIGHT = 34;
  const LEFT_MARGIN = 88;
  const RIGHT_MARGIN = 16;
  const CURSOR_FRACTION = 0.34;
  const RULER_STEPS = [100, 200, 500, 1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000];

  function clamp(v, lo, hi) {
    return Math.max(lo, Math.min(hi, v));
  }

  function hexToRgb(hex) {
    const m = String(hex || "#60A5FA").replace("#", "").match(/^([0-9a-f]{6})$/i);
    if (!m) return { r: 96, g: 165, b: 250 };
    const n = parseInt(m[1], 16);
    return { r: (n >> 16) & 255, g: (n >> 8) & 255, b: n & 255 };
  }

  function blendColor(baseHex, tintHex, alpha) {
    const a = clamp(alpha, 0, 1);
    const b = hexToRgb(baseHex);
    const t = hexToRgb(tintHex);
    const r = Math.round(b.r * (1 - a) + t.r * a);
    const g = Math.round(b.g * (1 - a) + t.g * a);
    const bl = Math.round(b.b * (1 - a) + t.b * a);
    return `rgb(${r}, ${g}, ${bl})`;
  }

  function roundRectPath(ctx, x, y, w, h, r) {
    const rad = Math.min(r, w / 2, h / 2);
    ctx.beginPath();
    ctx.moveTo(x + rad, y);
    ctx.lineTo(x + w - rad, y);
    ctx.quadraticCurveTo(x + w, y, x + w, y + rad);
    ctx.lineTo(x + w, y + h - rad);
    ctx.quadraticCurveTo(x + w, y + h, x + w - rad, y + h);
    ctx.lineTo(x + rad, y + h);
    ctx.quadraticCurveTo(x, y + h, x, y + h - rad);
    ctx.lineTo(x, y + rad);
    ctx.quadraticCurveTo(x, y, x + rad, y);
    ctx.closePath();
  }

  function chooseMajorTickMs(visibleDurationMs, plotWidth) {
    const minMs = (Math.max(1, visibleDurationMs) * 124) / Math.max(1, plotWidth);
    for (const step of RULER_STEPS) {
      if (step >= minMs) return step;
    }
    return RULER_STEPS[RULER_STEPS.length - 1];
  }

  function prevWordBoundary(text, pos) {
    let i = clamp(pos, 0, text.length);
    while (i > 0 && /\s/.test(text[i - 1])) i--;
    while (i > 0 && !/\s/.test(text[i - 1])) i--;
    return i;
  }

  function nextWordBoundary(text, pos) {
    let i = clamp(pos, 0, text.length);
    while (i < text.length && !/\s/.test(text[i])) i++;
    while (i < text.length && /\s/.test(text[i])) i++;
    return i;
  }

  class RythmoTimeline {
    constructor(canvas, callbacks = {}) {
      this.canvas = canvas;
      this.ctx = canvas.getContext("2d");
      this.cb = callbacks;

      this.doc = null;
      this.durationMs = 0;
      this.playheadMs = 0;
      this.visibleDurationMs = 8000;
      this.selectedLine = -1;
      this.selectedCue = -1;
      this.selectedTrack = 0;
      this.hoveredLine = -1;
      this.hoveredEdge = null; // { lineIndex, signIndex }
      this.hoveredPlayhead = false;
      this.cleanPresentation = false;

      this.fontFamily = '"Montserrat", -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif';
      this.fontWeight = "600";

      // Drag / scrub state
      this.scrubbingPlayhead = false;
      this.resizingEdge = null; // { lineIndex, signIndex }
      this.pendingClickEdit = null; // { lineIndex, cueIndex, x, y }

      // Direct in-band text editing
      this.editing = null; // { lineIndex, cueIndex, firstSeg, segCount, track, originalText, text, caret, anchor, caretVisible }
      this._caretTimer = setInterval(() => {
        if (this.editing) {
          this.editing.caretVisible = !this.editing.caretVisible;
          this.render();
        }
      }, 520);

      this._cachedLines = [];
      this._cachedMarkers = [];
      this._navTargets = [];

      this._bindEvents();
      this.resize();
    }

    setDocument(doc, durationMs) {
      this.doc = doc;
      if (typeof durationMs === "number" && durationMs > 0) {
        this.durationMs = durationMs;
      }
      this.rebuildCache();
      this.render();
    }

    setDurationMs(durationMs) {
      this.durationMs = Math.max(0, durationMs || 0);
      this.render();
    }

    setPlayhead(ms) {
      this.playheadMs = Math.max(0, ms);
      this.render();
    }

    setSelection(lineIndex, track) {
      this.selectedLine = typeof lineIndex === "number" ? lineIndex : -1;
      if (typeof track === "number" && track >= 0 && track <= 3) {
        this.selectedTrack = track;
      }
      if (this.selectedLine < 0) this.selectedCue = -1;
      this.render();
    }

    setCleanPresentation(enabled) {
      this.cleanPresentation = !!enabled;
      this.render();
    }

    setFont(family, weight = "600") {
      this.fontFamily = family;
      this.fontWeight = weight;
      this.render();
    }

    setVisibleDurationMs(ms) {
      this.visibleDurationMs = clamp(Math.round(ms), 1000, 120000);
      if (this.cb.onZoomChange) this.cb.onZoomChange(this.visibleDurationMs);
      this.render();
    }

    zoomIn() {
      this.setVisibleDurationMs(this.visibleDurationMs / 1.2);
    }

    zoomOut() {
      this.setVisibleDurationMs(this.visibleDurationMs * 1.2);
    }

    resetZoom() {
      this.setVisibleDurationMs(8000);
    }

    isEditingText() {
      return !!this.editing;
    }

    rebuildCache() {
      this._cachedLines = [];
      this._cachedMarkers = [];
      const navSet = new Set();

      if (!this.doc) {
        this._navTargets = [];
        return;
      }

      const fps = this.doc.fps || 25;

      this.doc.lines.forEach((line, lineIndex) => {
        const roleColor = this.doc.getRoleColor(line.roleId);
        const roleName = this.doc.getRoleName(line.roleId);
        const signs = line.lipsyncs.map((s) => ({
          positionMs: this.doc.positionForTimecode(s.timecode),
          color: roleColor
        }));

        const cues = [];
        if (line.textSegments && line.textSegments.length > 0 && signs.length >= 2) {
          for (let i = 0; i < line.textSegments.length; i++) {
            const seg = line.textSegments[i];
            const startMs = seg.start ? this.doc.positionForTimecode(seg.start) : signs[0].positionMs;
            const endMs = seg.end ? this.doc.positionForTimecode(seg.end) : (signs[i + 1] ? signs[i + 1].positionMs : startMs + 1500);
            const txt = seg.text || "";
            cues.push({
              startMs,
              endMs: Math.max(startMs + 180, endMs),
              text: txt,
              rows: txt ? txt.split("\n") : [""],
              firstSeg: i,
              segCount: 1
            });
          }
        } else {
          const bounds = this.doc.lineBoundsMs(line);
          const txt = line.text || "";
          cues.push({
            startMs: bounds.startMs,
            endMs: Math.max(bounds.startMs + 180, bounds.endMs),
            text: txt,
            rows: txt ? txt.split("\n") : [""],
            firstSeg: 0,
            segCount: Math.max(1, line.textSegments.length)
          });
        }

        let minMs = Infinity;
        let maxMs = -Infinity;
        for (const c of cues) {
          if (c.startMs < minMs) minMs = c.startMs;
          if (c.endMs > maxMs) maxMs = c.endMs;
          navSet.add(c.startMs);
        }
        for (const s of signs) {
          if (s.positionMs < minMs) minMs = s.positionMs;
          if (s.positionMs > maxMs) maxMs = s.positionMs;
        }

        this._cachedLines.push({
          lineIndex,
          track: line.track,
          role: roleName,
          roleColor,
          cues,
          signs,
          minMs: Number.isFinite(minMs) ? minMs : 0,
          maxMs: Number.isFinite(maxMs) ? maxMs : 1500
        });
      });

      this.doc.markers.forEach((m, markerIndex) => {
        const ms = this.doc.positionForTimecode(m.timecode);
        this._cachedMarkers.push({ markerIndex, positionMs: ms, loop: m.kind === "loop" });
        navSet.add(ms);
      });

      this._navTargets = Array.from(navSet).sort((a, b) => a - b);
    }

    resize() {
      const parent = this.canvas.parentElement;
      if (!parent) return;
      const rect = parent.getBoundingClientRect();
      const dpr = Math.max(1, window.devicePixelRatio || 1);
      const w = Math.max(100, Math.floor(rect.width));
      const h = Math.max(140, Math.floor(rect.height));
      if (this.canvas.width !== Math.round(w * dpr) || this.canvas.height !== Math.round(h * dpr)) {
        this.canvas.width = Math.round(w * dpr);
        this.canvas.height = Math.round(h * dpr);
      }
      this._logicalWidth = w;
      this._logicalHeight = h;
      this._dpr = dpr;
      this.render();
    }

    _metrics() {
      const w = this._logicalWidth || this.canvas.clientWidth || 800;
      const h = this._logicalHeight || this.canvas.clientHeight || 260;
      const plotWidth = Math.max(1, w - LEFT_MARGIN - RIGHT_MARGIN);
      const laneHeight = Math.max(1, Math.floor((h - RULER_HEIGHT) / 4));
      const cursorX = LEFT_MARGIN + plotWidth * CURSOR_FRACTION;
      const pxPerMs = plotWidth / Math.max(1, this.visibleDurationMs);
      const visibleStartMs = this.playheadMs - this.visibleDurationMs * CURSOR_FRACTION;
      return { w, h, plotWidth, laneHeight, cursorX, pxPerMs, visibleStartMs };
    }

    xForMs(ms, m = this._metrics()) {
      return LEFT_MARGIN + (ms - m.visibleStartMs) * m.pxPerMs;
    }

    msForX(x, m = this._metrics()) {
      return Math.round(m.visibleStartMs + (x - LEFT_MARGIN) / m.pxPerMs);
    }

    cueRect(cue, track, m = this._metrics()) {
      const laneY = RULER_HEIGHT + track * m.laneHeight;
      const blockY = laneY + 4;
      const blockH = Math.max(22, m.laneHeight - 8);
      const x1 = this.xForMs(cue.startMs, m);
      const w = Math.max(10, Math.round((cue.endMs - cue.startMs) * m.pxPerMs));
      return { x: x1, y: blockY, w, h: blockH };
    }

    hitTestEdge(x, y) {
      if (this.selectedLine < 0 || this.selectedLine >= this._cachedLines.length) return null;
      const line = this._cachedLines[this.selectedLine];
      if (!line || line.track < 0 || line.track > 3) return null;
      const m = this._metrics();
      const laneY = RULER_HEIGHT + line.track * m.laneHeight;
      if (y < laneY || y > laneY + m.laneHeight) return null;

      for (let i = 0; i < line.signs.length; i++) {
        const sx = this.xForMs(line.signs[i].positionMs, m);
        if (Math.abs(x - sx) <= 7) {
          return { lineIndex: this.selectedLine, signIndex: i };
        }
      }
      return null;
    }

    hitTestCue(x, y) {
      if (y < RULER_HEIGHT) return null;
      const m = this._metrics();
      const track = clamp(Math.floor((y - RULER_HEIGHT) / m.laneHeight), 0, 3);
      for (let li = this._cachedLines.length - 1; li >= 0; li--) {
        const line = this._cachedLines[li];
        if (line.track !== track) continue;
        for (let ci = 0; ci < line.cues.length; ci++) {
          const r = this.cueRect(line.cues[ci], track, m);
          if (x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h) {
            return { lineIndex: li, cueIndex: ci, track };
          }
        }
      }
      return null;
    }

    hitTestMarker(x, y) {
      if (y > RULER_HEIGHT + 12) return null;
      const m = this._metrics();
      for (const mk of this._cachedMarkers) {
        const mx = this.xForMs(mk.positionMs, m);
        if (Math.abs(x - mx) <= 7) return mk;
      }
      return null;
    }

    beginInlineEdit(lineIndex, cueIndex = 0) {
      if (lineIndex < 0 || lineIndex >= this._cachedLines.length) return;
      if (this.editing) this.finishInlineEdit(true);

      const line = this._cachedLines[lineIndex];
      const ci = clamp(cueIndex, 0, Math.max(0, line.cues.length - 1));
      const cue = line.cues[ci];
      if (!cue) return;

      this.selectedLine = lineIndex;
      this.selectedCue = ci;
      this.selectedTrack = line.track;
      const txt = cue.text || "";

      this.editing = {
        lineIndex,
        cueIndex: ci,
        firstSeg: cue.firstSeg,
        segCount: cue.segCount,
        track: line.track,
        originalText: txt,
        text: txt,
        caret: txt.length,
        anchor: 0,
        caretVisible: true
      };
      this.canvas.focus();
      this.render();
    }

    finishInlineEdit(commit) {
      if (!this.editing) return;
      const ed = this.editing;
      this.editing = null;

      if (commit && ed.text !== ed.originalText && this.cb.onTextEdit) {
        this.cb.onTextEdit(ed.lineIndex, ed.firstSeg, ed.segCount, ed.text);
      } else {
        this.rebuildCache();
      }
      this.render();
    }

    editAdjacentCue(direction) {
      if (!this.editing || !this._cachedLines.length) return;
      const curLine = this.editing.lineIndex;
      const curCue = this.editing.cueIndex;
      this.finishInlineEdit(true);

      // Build flat ordered list of cues by startMs
      const all = [];
      this._cachedLines.forEach((l, li) => {
        l.cues.forEach((c, ci) => {
          all.push({ li, ci, startMs: c.startMs });
        });
      });
      all.sort((a, b) => a.startMs - b.startMs);
      const idx = all.findIndex((item) => item.li === curLine && item.ci === curCue);
      if (idx < 0) return;
      const nextIdx = (idx + direction + all.length) % all.length;
      const target = all[nextIdx];
      if (this.cb.onSelectLine) this.cb.onSelectLine(target.li, this._cachedLines[target.li].track);
      if (this.cb.onSeek) this.cb.onSeek(target.startMs);
      this.beginInlineEdit(target.li, target.ci);
    }

    navigateToAdjacentCue(direction) {
      if (!this._navTargets.length) return;
      const cur = this.playheadMs;
      if (direction > 0) {
        const next = this._navTargets.find((t) => t > cur + 15);
        if (next !== undefined && this.cb.onSeek) this.cb.onSeek(next);
      } else {
        for (let i = this._navTargets.length - 1; i >= 0; i--) {
          if (this._navTargets[i] < cur - 15) {
            if (this.cb.onSeek) this.cb.onSeek(this._navTargets[i]);
            break;
          }
        }
      }
    }

    stepFrame(direction) {
      const fps = this.doc ? this.doc.fps : 25;
      const frameMs = 1000 / Math.max(1, fps);
      const nextMs = Math.max(0, Math.round(this.playheadMs + direction * frameMs));
      if (this.cb.onSeek) this.cb.onSeek(nextMs);
    }

    render() {
      const ctx = this.ctx;
      if (!ctx) return;
      const dpr = this._dpr || 1;
      const m = this._metrics();
      const { w, h, plotWidth, laneHeight, cursorX, pxPerMs, visibleStartMs } = m;
      const visibleEndMs = visibleStartMs + this.visibleDurationMs + 100;
      const effectiveSelTrack = this.cleanPresentation ? -1 : this.selectedTrack;
      const fps = this.doc ? this.doc.fps : 25;
      const { formatTimecode, formatMsAsTimecode } = window.RythmoDetx;

      ctx.save();
      ctx.scale(dpr, dpr);

      // 1. Background & Lanes
      ctx.fillStyle = "#111113";
      ctx.fillRect(0, 0, w, h);

      ctx.fillStyle = "#18181B";
      ctx.fillRect(LEFT_MARGIN, 0, w - LEFT_MARGIN, RULER_HEIGHT);

      for (let t = 0; t < 4; t++) {
        const y = RULER_HEIGHT + t * laneHeight;
        const selected = t === effectiveSelTrack;
        if (selected || t % 2 === 0) {
          ctx.fillStyle = selected ? "#18181C" : "#141417";
          ctx.fillRect(LEFT_MARGIN, y, w - LEFT_MARGIN, laneHeight);
        }
        ctx.strokeStyle = "#222226";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.moveTo(LEFT_MARGIN, y + laneHeight + 0.5);
        ctx.lineTo(w - RIGHT_MARGIN, y + laneHeight + 0.5);
        ctx.stroke();
      }

      ctx.strokeStyle = "#26262C";
      ctx.beginPath();
      ctx.moveTo(LEFT_MARGIN, RULER_HEIGHT - 0.5);
      ctx.lineTo(w, RULER_HEIGHT - 0.5);
      ctx.stroke();

      // 2. Adaptive Timecode Ruler
      const majorTickMs = chooseMajorTickMs(this.visibleDurationMs, plotWidth);
      const minorTickMs = Math.max(20, Math.round(majorTickMs / 5));
      const firstMinor = Math.floor(visibleStartMs / minorTickMs) * minorTickMs;

      ctx.font = `500 11px ${this.fontFamily}`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";

      for (let ms = firstMinor; ms <= visibleEndMs + majorTickMs; ms += minorTickMs) {
        if (ms < 0) continue;
        const xi = Math.round(this.xForMs(ms, m));
        if (xi < LEFT_MARGIN - 50 || xi > w - RIGHT_MARGIN) continue;
        const rem = ((ms % majorTickMs) + majorTickMs) % majorTickMs;
        const isMajor = rem === 0;
        if (xi >= LEFT_MARGIN) {
          ctx.strokeStyle = isMajor ? "#3A3A42" : "#26262C";
          ctx.beginPath();
          ctx.moveTo(xi + 0.5, RULER_HEIGHT - (isMajor ? 7 : 3));
          ctx.lineTo(xi + 0.5, RULER_HEIGHT - 2);
          ctx.stroke();

          if (isMajor) {
            ctx.strokeStyle = "rgba(255, 255, 255, 0.04)";
            ctx.beginPath();
            ctx.moveTo(xi + 0.5, RULER_HEIGHT);
            ctx.lineTo(xi + 0.5, h);
            ctx.stroke();
          }
        }
        if (isMajor) {
          ctx.fillStyle = "#9A9AA4";
          const lbl = this.doc ? formatTimecode(this.doc.timecodeForPosition(ms)) : formatMsAsTimecode(ms, fps);
          ctx.fillText(lbl, xi, (RULER_HEIGHT - 6) / 2);
        }
      }

      // 3. Cues & Stretched Text
      ctx.save();
      ctx.beginPath();
      ctx.rect(LEFT_MARGIN, RULER_HEIGHT, plotWidth, h - RULER_HEIGHT);
      ctx.clip();

      for (let li = 0; li < this._cachedLines.length; li++) {
        const line = this._cachedLines[li];
        if (line.track < 0 || line.track > 3) continue;
        if (line.maxMs < visibleStartMs - 100 || line.minMs > visibleEndMs + 100) continue;

        const selected = !this.cleanPresentation && li === this.selectedLine;
        const hovered = !this.cleanPresentation && li === this.hoveredLine;

        for (let ci = 0; ci < line.cues.length; ci++) {
          const cue = line.cues[ci];
          if (cue.endMs < visibleStartMs - 50 || cue.startMs > visibleEndMs + 50) continue;

          const isEditing = !this.cleanPresentation &&
            this.editing &&
            this.editing.lineIndex === li &&
            this.editing.cueIndex === ci;

          const rect = this.cueRect(cue, line.track, m);
          const activeAtPlayhead = this.playheadMs >= cue.startMs && this.playheadMs <= cue.endMs;

          // Card background
          const fill = isEditing
            ? blendColor("#26262D", line.roleColor, 0.12)
            : blendColor("#1B1B20", line.roleColor, activeAtPlayhead ? 0.12 : 0.08);
          roundRectPath(ctx, rect.x + 0.5, rect.y + 0.5, rect.w - 1, rect.h - 1, 5);
          ctx.fillStyle = fill;
          ctx.fill();

          if (isEditing) {
            ctx.strokeStyle = "#FFFFFF";
            ctx.lineWidth = 1.8;
          } else if (selected) {
            ctx.strokeStyle = "#D4D4DC";
            ctx.lineWidth = 1.4;
          } else if (hovered) {
            ctx.strokeStyle = "#52525E";
            ctx.lineWidth = 1.0;
          } else if (activeAtPlayhead) {
            ctx.strokeStyle = blendColor("#3A3A44", line.roleColor, 0.45);
            ctx.lineWidth = 1.0;
          } else {
            ctx.strokeStyle = "#2E2E36";
            ctx.lineWidth = 1.0;
          }
          ctx.stroke();

          // Left role accent bar
          if (rect.h > 12) {
            roundRectPath(ctx, rect.x + 2.5, rect.y + 3.5, 3, rect.h - 7, 1.5);
            ctx.fillStyle = line.roleColor;
            ctx.fill();
          }

          // Clip inner content
          ctx.save();
          ctx.beginPath();
          ctx.rect(rect.x + 6, rect.y + 1, Math.max(1, rect.w - 10), Math.max(1, rect.h - 3));
          ctx.clip();

          // Role name
          const roleH = rect.h >= 42 ? 15 : 11;
          if (rect.w >= 36) {
            ctx.font = `600 10.5px ${this.fontFamily}`;
            ctx.fillStyle = blendColor("#B4B4BE", line.roleColor, 0.35);
            ctx.textAlign = "left";
            ctx.textBaseline = "middle";
            ctx.fillText(line.role, rect.x + 10, rect.y + 1 + roleH / 2);
          }

          // Text area
          const textX = rect.x + 10;
          const textY = rect.y + roleH + 1;
          const textW = Math.max(2, rect.w - 16);
          const textH = Math.max(6, rect.h - roleH - 4);

          const displayRows = isEditing
            ? (this.editing.text.length ? this.editing.text.split("\n") : [""])
            : cue.rows;
          const rowCount = Math.max(1, displayRows.length);
          const rowH = textH / rowCount;
          const pixelSize = clamp(Math.floor((rowH * 0.78)), 11, 28);

          if (isEditing && !this.editing.text.length) {
            ctx.font = `400 ${Math.min(14, pixelSize)}px ${this.fontFamily}`;
            ctx.fillStyle = "#6E6E78";
            ctx.textAlign = "left";
            ctx.textBaseline = "middle";
            ctx.fillText("Écrire la réplique…", textX, textY + textH / 2);
          }

          ctx.font = `${this.fontWeight} ${pixelSize}px ${this.fontFamily}`;
          ctx.textAlign = "left";
          ctx.textBaseline = "middle";

          const selMin = isEditing ? Math.min(this.editing.caret, this.editing.anchor) : 0;
          const selMax = isEditing ? Math.max(this.editing.caret, this.editing.anchor) : 0;
          let globalOffset = 0;

          for (let r = 0; r < rowCount; r++) {
            const rowStr = displayRows[r] || "";
            const rowTop = textY + r * rowH;
            const rowCenterY = rowTop + rowH / 2;
            const natW = rowStr ? ctx.measureText(rowStr).width : 0;
            const stretchX = natW > 0 ? clamp(textW / natW, 0.25, 12) : 1;

            if (isEditing && selMin !== selMax && selMax > globalOffset && selMin < globalOffset + rowStr.length) {
              const ls = clamp(selMin - globalOffset, 0, rowStr.length);
              const le = clamp(selMax - globalOffset, 0, rowStr.length);
              const sx1 = textX + ctx.measureText(rowStr.slice(0, ls)).width * stretchX;
              const sx2 = textX + ctx.measureText(rowStr.slice(0, le)).width * stretchX;
              ctx.fillStyle = "rgba(96, 165, 250, 0.38)";
              ctx.fillRect(Math.min(sx1, sx2), rowTop + 1, Math.max(2, Math.abs(sx2 - sx1)), rowH - 2);
            }

            if (rowStr) {
              ctx.save();
              ctx.translate(textX, rowCenterY);
              if (Math.abs(stretchX - 1) > 0.002) {
                ctx.scale(stretchX, 1);
              }
              ctx.fillStyle = isEditing ? "#FFFFFF" : "#F4F4F7";
              ctx.fillText(rowStr, 0, 0);
              ctx.restore();
            }

            if (isEditing && this.editing.caretVisible && this.editing.caret >= globalOffset && this.editing.caret <= globalOffset + rowStr.length) {
              const localC = clamp(this.editing.caret - globalOffset, 0, rowStr.length);
              let cx = textX + ctx.measureText(rowStr.slice(0, localC)).width * stretchX;
              cx = clamp(cx, textX, Math.max(textX, textX + textW - 2));
              ctx.fillStyle = "#FFFFFF";
              ctx.fillRect(cx - 1, rowTop + 2, 2, Math.max(8, rowH - 4));
            }

            globalOffset += rowStr.length + 1;
          }

          ctx.restore(); // inner clip
        }

        // Lipsync ticks
        for (let si = 0; si < line.signs.length; si++) {
          const sign = line.signs[si];
          if (sign.positionMs < visibleStartMs || sign.positionMs > visibleEndMs) continue;
          const xi = Math.round(this.xForMs(sign.positionMs, m));
          const laneY = RULER_HEIGHT + line.track * laneHeight;
          ctx.strokeStyle = line.roleColor;
          ctx.globalAlpha = selected ? 0.85 : 0.55;
          ctx.lineWidth = selected ? 1.5 : 1;
          ctx.beginPath();
          ctx.moveTo(xi + 0.5, laneY + 6);
          ctx.lineTo(xi + 0.5, laneY + laneHeight - 6);
          ctx.stroke();
          ctx.globalAlpha = 1;
        }

        // Draggable edge handles when selected
        if (selected && (!this.editing || this.editing.lineIndex !== li)) {
          const laneY = RULER_HEIGHT + line.track * laneHeight;
          const midY = laneY + laneHeight / 2;
          for (let si = 0; si < line.signs.length; si++) {
            const sign = line.signs[si];
            if (sign.positionMs < visibleStartMs - 40 || sign.positionMs > visibleEndMs + 40) continue;
            const xf = this.xForMs(sign.positionMs, m);
            const activeEdge =
              (this.hoveredEdge && this.hoveredEdge.lineIndex === li && this.hoveredEdge.signIndex === si) ||
              (this.resizingEdge && this.resizingEdge.lineIndex === li && this.resizingEdge.signIndex === si);
            roundRectPath(ctx, xf - 3, midY - 9, 6, 18, 2);
            ctx.fillStyle = activeEdge ? "#FBBF24" : "#E4E4E7";
            ctx.fill();
            ctx.strokeStyle = "#18181B";
            ctx.lineWidth = 1;
            ctx.stroke();
          }
        }
      }

      ctx.restore(); // plot clip

      // 4. Shot Markers
      for (const mk of this._cachedMarkers) {
        if (mk.positionMs < visibleStartMs || mk.positionMs > visibleEndMs) continue;
        const xi = Math.round(this.xForMs(mk.positionMs, m));
        if (xi < LEFT_MARGIN || xi > w - RIGHT_MARGIN) continue;
        ctx.save();
        ctx.strokeStyle = mk.loop ? "#A1A1AA" : "#D4D4D8";
        ctx.lineWidth = 1;
        ctx.setLineDash([4, 4]);
        ctx.beginPath();
        ctx.moveTo(xi + 0.5, RULER_HEIGHT);
        ctx.lineTo(xi + 0.5, h);
        ctx.stroke();
        ctx.setLineDash([]);
        ctx.fillStyle = mk.loop ? "#A1A1AA" : "#D4D4D8";
        ctx.fillRect(xi - 2, RULER_HEIGHT - 6, 5, 5);
        ctx.restore();
      }

      // 5. Left Sidebar (Piste 1..4)
      ctx.fillStyle = "#18181B";
      ctx.fillRect(0, 0, LEFT_MARGIN, h);

      if (!this.cleanPresentation) {
        ctx.font = `500 11px ${this.fontFamily}`;
        ctx.fillStyle = "#82828C";
        ctx.textAlign = "left";
        ctx.textBaseline = "middle";
        ctx.fillText("Timecode", 12, RULER_HEIGHT / 2);
      }

      ctx.strokeStyle = "#26262C";
      ctx.beginPath();
      ctx.moveTo(0, RULER_HEIGHT - 0.5);
      ctx.lineTo(LEFT_MARGIN, RULER_HEIGHT - 0.5);
      ctx.stroke();

      ctx.font = `600 12px ${this.fontFamily}`;
      for (let t = 0; t < 4; t++) {
        const y = RULER_HEIGHT + t * laneHeight;
        const selected = t === effectiveSelTrack;
        ctx.fillStyle = selected ? "#1E1E23" : (t % 2 ? "#141417" : "#16161A");
        ctx.fillRect(0, y, LEFT_MARGIN, laneHeight);

        if (selected) {
          ctx.fillStyle = "#E4E4E7";
          ctx.fillRect(0, y, 2, laneHeight);
        }

        ctx.strokeStyle = "#222226";
        ctx.beginPath();
        ctx.moveTo(0, y + laneHeight + 0.5);
        ctx.lineTo(LEFT_MARGIN, y + laneHeight + 0.5);
        ctx.stroke();

        ctx.fillStyle = selected ? "#F4F4F6" : "#84848E";
        ctx.textAlign = "left";
        ctx.textBaseline = "middle";
        ctx.fillText(`Piste ${t + 1}`, 12, y + laneHeight / 2);
      }

      ctx.strokeStyle = "#26262B";
      ctx.beginPath();
      ctx.moveTo(LEFT_MARGIN + 0.5, 0);
      ctx.lineTo(LEFT_MARGIN + 0.5, h);
      ctx.stroke();

      // 6. Stationary Red Barre Rythmo
      const playheadColor = (this.scrubbingPlayhead || this.hoveredPlayhead) ? "#F2555A" : "#E5484D";
      ctx.fillStyle = playheadColor;
      ctx.fillRect(Math.round(cursorX) - 1, RULER_HEIGHT - 1, 2, h - RULER_HEIGHT + 1);

      ctx.beginPath();
      ctx.moveTo(cursorX - 5.5, RULER_HEIGHT - 7.5);
      ctx.lineTo(cursorX + 5.5, RULER_HEIGHT - 7.5);
      ctx.lineTo(cursorX, RULER_HEIGHT + 2);
      ctx.closePath();
      ctx.fill();

      ctx.restore();
    }

    _bindEvents() {
      const getPos = (e) => {
        const rect = this.canvas.getBoundingClientRect();
        return { x: e.clientX - rect.left, y: e.clientY - rect.top };
      };

      this.canvas.addEventListener("mousedown", (e) => {
        if (e.button !== 0) return;
        this.canvas.focus();
        const { x, y } = getPos(e);
        const m = this._metrics();

        // Sidebar track click
        if (x < LEFT_MARGIN && y >= RULER_HEIGHT) {
          const t = clamp(Math.floor((y - RULER_HEIGHT) / m.laneHeight), 0, 3);
          this.selectedTrack = t;
          if (this.cb.onSelectLine) this.cb.onSelectLine(this.selectedLine, t);
          this.render();
          return;
        }

        // Playhead drag or Ruler scrub
        if (Math.abs(x - m.cursorX) <= 6 || y < RULER_HEIGHT) {
          if (this.editing) this.finishInlineEdit(true);
          this.scrubbingPlayhead = true;
          if (y < RULER_HEIGHT && Math.abs(x - m.cursorX) > 6 && this.cb.onSeek) {
            this.cb.onSeek(Math.max(0, this.msForX(x, m)));
          }
          this._scrubStartX = x;
          this._scrubStartMs = this.playheadMs;
          this.render();
          return;
        }

        // Edge handle drag
        const edge = this.hitTestEdge(x, y);
        if (edge) {
          if (this.editing) this.finishInlineEdit(true);
          this.resizingEdge = edge;
          if (this.cb.onResizeTransaction) this.cb.onResizeTransaction(true);
          return;
        }

        // Cue hit
        const hit = this.hitTestCue(x, y);
        if (hit) {
          if (this.editing && this.editing.lineIndex === hit.lineIndex && this.editing.cueIndex === hit.cueIndex) {
            // Place caret inside editing cue
            this.editing.caret = this.editing.text.length;
            this.editing.anchor = this.editing.caret;
            this.render();
            return;
          }
          if (this.editing) this.finishInlineEdit(true);

          const wasAlreadySelected = this.selectedLine === hit.lineIndex;
          this.selectedLine = hit.lineIndex;
          this.selectedCue = hit.cueIndex;
          this.selectedTrack = hit.track;
          if (this.cb.onSelectLine) this.cb.onSelectLine(hit.lineIndex, hit.track);

          if (wasAlreadySelected) {
            this.pendingClickEdit = { lineIndex: hit.lineIndex, cueIndex: hit.cueIndex, x, y };
          }
          this.render();
          return;
        }

        // Empty lane click
        if (this.editing) this.finishInlineEdit(true);
        const track = clamp(Math.floor((y - RULER_HEIGHT) / m.laneHeight), 0, 3);
        this.selectedLine = -1;
        this.selectedCue = -1;
        this.selectedTrack = track;
        if (this.cb.onSelectLine) this.cb.onSelectLine(-1, track);
        this.render();
      });

      this.canvas.addEventListener("dblclick", (e) => {
        const { x, y } = getPos(e);
        this.pendingClickEdit = null;
        const hit = this.hitTestCue(x, y);
        if (hit) {
          this.beginInlineEdit(hit.lineIndex, hit.cueIndex);
        }
      });

      window.addEventListener("mousemove", (e) => {
        const { x, y } = getPos(e);
        const m = this._metrics();

        if (this.scrubbingPlayhead) {
          const dx = x - this._scrubStartX;
          const deltaMs = dx / m.pxPerMs;
          const nextMs = Math.max(0, Math.round(this._scrubStartMs + deltaMs));
          if (this.cb.onSeek) this.cb.onSeek(nextMs);
          return;
        }

        if (this.resizingEdge) {
          const targetMs = Math.max(0, this.msForX(x, m));
          if (this.cb.onResizeEdge) {
            this.cb.onResizeEdge(this.resizingEdge.lineIndex, this.resizingEdge.signIndex, targetMs);
          }
          return;
        }

        if (this.pendingClickEdit) {
          if (Math.hypot(x - this.pendingClickEdit.x, y - this.pendingClickEdit.y) > 4) {
            this.pendingClickEdit = null;
          }
        }

        if (e.target === this.canvas) {
          const edge = this.hitTestEdge(x, y);
          const cue = edge ? null : this.hitTestCue(x, y);
          const overPlayhead = Math.abs(x - m.cursorX) <= 6;
          this.hoveredEdge = edge;
          this.hoveredLine = cue ? cue.lineIndex : -1;
          this.hoveredPlayhead = overPlayhead;

          if (edge || overPlayhead) this.canvas.style.cursor = "ew-resize";
          else if (cue) this.canvas.style.cursor = "pointer";
          else this.canvas.style.cursor = "default";
          this.render();
        }
      });

      window.addEventListener("mouseup", () => {
        if (this.scrubbingPlayhead) {
          this.scrubbingPlayhead = false;
          this.render();
        }
        if (this.resizingEdge) {
          this.resizingEdge = null;
          if (this.cb.onResizeTransaction) this.cb.onResizeTransaction(false);
          this.render();
        }
        if (this.pendingClickEdit) {
          const p = this.pendingClickEdit;
          this.pendingClickEdit = null;
          this.beginInlineEdit(p.lineIndex, p.cueIndex);
        }
      });

      this.canvas.addEventListener("mouseleave", () => {
        this.hoveredLine = -1;
        this.hoveredEdge = null;
        this.hoveredPlayhead = false;
        this.render();
      });

      this.canvas.addEventListener("wheel", (e) => {
        e.preventDefault();
        const m = this._metrics();
        if (e.ctrlKey || e.metaKey) {
          const factor = e.deltaY < 0 ? 1 / 1.12 : 1.12;
          this.setVisibleDurationMs(this.visibleDurationMs * factor);
          return;
        }
        if (Math.abs(e.deltaX) > Math.abs(e.deltaY) || e.shiftKey) {
          const deltaPx = Math.abs(e.deltaX) > Math.abs(e.deltaY) ? e.deltaX : e.deltaY;
          const deltaMs = deltaPx / m.pxPerMs;
          if (this.cb.onSeek) this.cb.onSeek(Math.max(0, Math.round(this.playheadMs + deltaMs)));
        } else {
          const factor = e.deltaY < 0 ? 1 / 1.12 : 1.12;
          this.setVisibleDurationMs(this.visibleDurationMs * factor);
        }
      }, { passive: false });

      this.canvas.addEventListener("contextmenu", (e) => {
        e.preventDefault();
        const { x, y } = getPos(e);
        const m = this._metrics();
        const hit = this.hitTestCue(x, y);
        const marker = this.hitTestMarker(x, y);
        const track = clamp(Math.floor((y - RULER_HEIGHT) / m.laneHeight), 0, 3);
        const atMs = Math.max(0, this.msForX(x, m));
        if (this.cb.onContextMenu) {
          this.cb.onContextMenu({
            clientX: e.clientX,
            clientY: e.clientY,
            hit,
            marker,
            track,
            atMs
          });
        }
      });

      this.canvas.addEventListener("keydown", (e) => {
        if (this.editing) {
          this._handleEditKey(e);
          return;
        }

        const ctrl = e.ctrlKey || e.metaKey;
        if (!ctrl && !e.altKey && !e.shiftKey && (e.key === "ArrowLeft" || e.key === "ArrowRight")) {
          e.preventDefault();
          this.navigateToAdjacentCue(e.key === "ArrowRight" ? 1 : -1);
          return;
        }
        if ((e.altKey || e.shiftKey) && (e.key === "ArrowLeft" || e.key === "ArrowRight")) {
          e.preventDefault();
          this.stepFrame(e.key === "ArrowRight" ? 1 : -1);
          return;
        }
        if (e.key === "F2" && this.selectedLine >= 0) {
          e.preventDefault();
          this.beginInlineEdit(this.selectedLine, Math.max(0, this.selectedCue));
          return;
        }
        if ((e.key === "Delete" || e.key === "Backspace") && this.selectedLine >= 0) {
          e.preventDefault();
          if (this.cb.onDeleteLine) this.cb.onDeleteLine(this.selectedLine);
          return;
        }
        if (e.key === "+" || e.key === "=") {
          e.preventDefault();
          this.setVisibleDurationMs(this.visibleDurationMs / 1.12);
          return;
        }
        if (e.key === "-" || e.key === "_") {
          e.preventDefault();
          this.setVisibleDurationMs(this.visibleDurationMs * 1.12);
          return;
        }
        if (e.key === "Enter") {
          e.preventDefault();
          if (this.selectedLine >= 0) {
            this.beginInlineEdit(this.selectedLine, Math.max(0, this.selectedCue));
          } else if (this.cb.onInsertAt) {
            this.cb.onInsertAt(this.selectedTrack, this.playheadMs);
          }
          return;
        }
        if (ctrl && e.key.toLowerCase() === "k" && this.selectedLine >= 0) {
          e.preventDefault();
          if (this.cb.onSplitLine) this.cb.onSplitLine(this.selectedLine);
        }
      });
    }

    _handleEditKey(e) {
      const ed = this.editing;
      if (!ed) return;
      const ctrl = e.ctrlKey || e.metaKey;
      const shift = e.shiftKey;
      const alt = e.altKey;
      const hasSel = ed.caret !== ed.anchor;

      const deleteSelection = () => {
        const s = Math.min(ed.caret, ed.anchor);
        const len = Math.abs(ed.caret - ed.anchor);
        ed.text = ed.text.slice(0, s) + ed.text.slice(s + len);
        ed.caret = s;
        ed.anchor = s;
      };

      const touch = () => {
        ed.caretVisible = true;
        this.render();
      };

      if (e.key === "Escape") {
        e.preventDefault();
        this.finishInlineEdit(false);
        return;
      }
      if (e.key === "Tab") {
        e.preventDefault();
        this.editAdjacentCue(shift ? -1 : 1);
        return;
      }
      if (e.key === "Enter") {
        e.preventDefault();
        if (shift || alt) {
          if (hasSel) deleteSelection();
          ed.text = ed.text.slice(0, ed.caret) + "\n" + ed.text.slice(ed.caret);
          ed.caret++;
          ed.anchor = ed.caret;
          touch();
        } else {
          this.finishInlineEdit(true);
        }
        return;
      }
      if (ctrl && e.key.toLowerCase() === "a") {
        e.preventDefault();
        ed.anchor = 0;
        ed.caret = ed.text.length;
        touch();
        return;
      }
      if (ctrl && e.key.toLowerCase() === "c") {
        if (hasSel && navigator.clipboard) {
          const s = Math.min(ed.caret, ed.anchor);
          const len = Math.abs(ed.caret - ed.anchor);
          navigator.clipboard.writeText(ed.text.slice(s, s + len)).catch(() => {});
        }
        e.preventDefault();
        return;
      }
      if (ctrl && e.key.toLowerCase() === "x") {
        if (hasSel) {
          const s = Math.min(ed.caret, ed.anchor);
          const len = Math.abs(ed.caret - ed.anchor);
          if (navigator.clipboard) navigator.clipboard.writeText(ed.text.slice(s, s + len)).catch(() => {});
          deleteSelection();
          touch();
        }
        e.preventDefault();
        return;
      }
      if (ctrl && e.key.toLowerCase() === "v") {
        e.preventDefault();
        if (navigator.clipboard) {
          navigator.clipboard.readText().then((clip) => {
            if (!this.editing || !clip) return;
            const clean = clip.replace(/\r\n?/g, "\n");
            if (this.editing.caret !== this.editing.anchor) deleteSelection();
            this.editing.text = this.editing.text.slice(0, this.editing.caret) + clean + this.editing.text.slice(this.editing.caret);
            this.editing.caret += clean.length;
            this.editing.anchor = this.editing.caret;
            touch();
          }).catch(() => {});
        }
        return;
      }
      if (e.key === "ArrowLeft") {
        e.preventDefault();
        if (ctrl) ed.caret = 0;
        else if (alt) ed.caret = prevWordBoundary(ed.text, ed.caret);
        else if (hasSel && !shift) ed.caret = Math.min(ed.caret, ed.anchor);
        else if (ed.caret > 0) ed.caret--;
        if (!shift) ed.anchor = ed.caret;
        touch();
        return;
      }
      if (e.key === "ArrowRight") {
        e.preventDefault();
        if (ctrl) ed.caret = ed.text.length;
        else if (alt) ed.caret = nextWordBoundary(ed.text, ed.caret);
        else if (hasSel && !shift) ed.caret = Math.max(ed.caret, ed.anchor);
        else if (ed.caret < ed.text.length) ed.caret++;
        if (!shift) ed.anchor = ed.caret;
        touch();
        return;
      }
      if (e.key === "Home" || e.key === "ArrowUp") {
        e.preventDefault();
        ed.caret = 0;
        if (!shift) ed.anchor = 0;
        touch();
        return;
      }
      if (e.key === "End" || e.key === "ArrowDown") {
        e.preventDefault();
        ed.caret = ed.text.length;
        if (!shift) ed.anchor = ed.caret;
        touch();
        return;
      }
      if (e.key === "Backspace") {
        e.preventDefault();
        if (hasSel) {
          deleteSelection();
        } else if (ed.caret > 0) {
          const target = ctrl ? 0 : (alt ? prevWordBoundary(ed.text, ed.caret) : ed.caret - 1);
          ed.text = ed.text.slice(0, target) + ed.text.slice(ed.caret);
          ed.caret = target;
          ed.anchor = target;
        }
        touch();
        return;
      }
      if (e.key === "Delete") {
        e.preventDefault();
        if (hasSel) {
          deleteSelection();
        } else if (ed.caret < ed.text.length) {
          const target = alt ? nextWordBoundary(ed.text, ed.caret) : ed.caret + 1;
          ed.text = ed.text.slice(0, ed.caret) + ed.text.slice(target);
          ed.anchor = ed.caret;
        }
        touch();
        return;
      }

      if (e.key.length === 1 && !ctrl && !e.metaKey) {
        e.preventDefault();
        if (hasSel) deleteSelection();
        ed.text = ed.text.slice(0, ed.caret) + e.key + ed.text.slice(ed.caret);
        ed.caret++;
        ed.anchor = ed.caret;
        touch();
      }
    }
  }

  window.RythmoTimeline = RythmoTimeline;
})();
