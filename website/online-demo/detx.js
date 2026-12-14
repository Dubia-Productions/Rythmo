(() => {
  const DEFAULT_ROLE_COLORS = ["#60A5FA", "#34D399", "#F472B6", "#FBBF24", "#A78BFA", "#FB7185"];

  function clamp(v, lo, hi) {
    return Math.max(lo, Math.min(hi, v));
  }

  function parseTimecode(str) {
    if (!str || typeof str !== "string") return { hours: 0, minutes: 0, seconds: 0, frames: 0 };
    const m = str.trim().match(/^(\d{1,2}):(\d{1,2}):(\d{1,2})[:;.](\d{1,3})$/);
    if (!m) return { hours: 0, minutes: 0, seconds: 0, frames: 0 };
    return {
      hours: parseInt(m[1], 10) || 0,
      minutes: clamp(parseInt(m[2], 10) || 0, 0, 59),
      seconds: clamp(parseInt(m[3], 10) || 0, 0, 59),
      frames: Math.max(0, parseInt(m[4], 10) || 0)
    };
  }

  function formatTimecode(tc) {
    const h = String(clamp(tc.hours || 0, 0, 99)).padStart(2, "0");
    const m = String(clamp(tc.minutes || 0, 0, 59)).padStart(2, "0");
    const s = String(clamp(tc.seconds || 0, 0, 59)).padStart(2, "0");
    const f = String(clamp(tc.frames || 0, 0, 99)).padStart(2, "0");
    return `${h}:${m}:${s}:${f}`;
  }

  function timecodeToFrames(tc, fps) {
    const rate = Math.max(1, Math.round(fps || 25));
    return ((tc.hours * 3600 + tc.minutes * 60 + tc.seconds) * rate) + tc.frames;
  }

  function framesToTimecode(totalFrames, fps) {
    const rate = Math.max(1, Math.round(fps || 25));
    const safe = Math.max(0, Math.round(totalFrames));
    const frames = safe % rate;
    const totalSec = Math.floor(safe / rate);
    const seconds = totalSec % 60;
    const totalMin = Math.floor(totalSec / 60);
    const minutes = totalMin % 60;
    const hours = Math.floor(totalMin / 60);
    return { hours, minutes, seconds, frames };
  }

  function timecodeToMs(tc, fps) {
    const rate = Math.max(1, fps || 25);
    return Math.round((timecodeToFrames(tc, rate) * 1000) / rate);
  }

  function msToTimecode(ms, fps) {
    const rate = Math.max(1, fps || 25);
    const frames = Math.max(0, Math.round((Math.max(0, ms) * rate) / 1000));
    return framesToTimecode(frames, rate);
  }

  function formatMsAsTimecode(ms, fps) {
    return formatTimecode(msToTimecode(ms, fps));
  }

  function escapeXml(str) {
    return String(str ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&apos;");
  }

  class DetxDocument {
    constructor(fps = 25) {
      this.fps = fps;
      this.videoStart = { hours: 0, minutes: 0, seconds: 0, frames: 0 };
      this.videoPath = "";
      this.roles = [
        { id: "role_1", name: "Personnage 1", color: "#60A5FA", gender: "neutral", description: "" },
        { id: "role_2", name: "Personnage 2", color: "#34D399", gender: "neutral", description: "" }
      ];
      this.lines = [];
      this.markers = [];
      this._nextRoleSeq = 3;
    }

    positionForTimecode(tc) {
      const rate = Math.max(1, this.fps || 25);
      const eventFrames = timecodeToFrames(tc, rate);
      const baseFrames = timecodeToFrames(this.videoStart, rate);
      return Math.round(((eventFrames - baseFrames) * 1000) / rate);
    }

    timecodeForPosition(ms) {
      const rate = Math.max(1, this.fps || 25);
      const baseFrames = timecodeToFrames(this.videoStart, rate);
      const offsetFrames = Math.round((ms * rate) / 1000);
      return framesToTimecode(Math.max(0, baseFrames + offsetFrames), rate);
    }

    clone() {
      const copy = new DetxDocument(this.fps);
      copy.roles = this.roles.map((r) => ({ ...r }));
      copy.lines = this.lines.map((l) => ({
        roleId: l.roleId,
        track: l.track,
        voice: l.voice,
        kind: l.kind,
        text: l.text,
        lipsyncs: l.lipsyncs.map((s) => ({ timecode: { ...s.timecode }, kind: s.kind, linked: s.linked })),
        textSegments: l.textSegments.map((seg) => ({
          text: seg.text,
          start: seg.start ? { ...seg.start } : null,
          end: seg.end ? { ...seg.end } : null
        }))
      }));
      copy.markers = this.markers.map((m) => ({ kind: m.kind, timecode: { ...m.timecode } }));
      copy._nextRoleSeq = this._nextRoleSeq;
      return copy;
    }

    getRole(roleId) {
      return this.roles.find((r) => r.id === roleId) || null;
    }

    getRoleName(roleId) {
      const r = this.getRole(roleId);
      return r ? r.name : (roleId || "Sans rôle");
    }

    getRoleColor(roleId) {
      const r = this.getRole(roleId);
      if (!r || !r.color || r.color === "#000000") return "#60A5FA";
      return r.color;
    }

    addRole(name, color) {
      const id = `role_${this._nextRoleSeq++}`;
      const chosenColor = color || DEFAULT_ROLE_COLORS[this.roles.length % DEFAULT_ROLE_COLORS.length];
      const role = { id, name: name.trim() || `Personnage ${this.roles.length + 1}`, color: chosenColor, gender: "neutral", description: "" };
      this.roles.push(role);
      return role;
    }

    updateRole(id, { name, color }) {
      const role = this.getRole(id);
      if (!role) return;
      if (typeof name === "string" && name.trim()) role.name = name.trim();
      if (typeof color === "string" && /^#[0-9a-fA-F]{6}$/.test(color)) role.color = color;
    }

    removeRole(id) {
      this.roles = this.roles.filter((r) => r.id !== id);
      const fallback = this.roles[0] ? this.roles[0].id : "";
      for (const line of this.lines) {
        if (line.roleId === id) line.roleId = fallback;
      }
    }

    lineBoundsMs(line) {
      let minMs = Infinity;
      let maxMs = -Infinity;
      for (const s of line.lipsyncs) {
        const ms = this.positionForTimecode(s.timecode);
        if (ms < minMs) minMs = ms;
        if (ms > maxMs) maxMs = ms;
      }
      if (!Number.isFinite(minMs)) return { startMs: 0, endMs: 1500 };
      if (maxMs <= minMs) maxMs = minMs + 1500;
      return { startMs: minMs, endMs: maxMs };
    }

    addLine(roleId, track, startMs, endMs, text = "") {
      const inMs = Math.max(0, Math.round(startMs));
      const outMs = Math.max(inMs + 200, Math.round(endMs));
      const inTc = this.timecodeForPosition(inMs);
      const outTc = this.timecodeForPosition(outMs);
      const resolvedRole = roleId || (this.roles[0] ? this.roles[0].id : "");
      const line = {
        roleId: resolvedRole,
        track: clamp(track || 0, 0, 3),
        voice: "on",
        kind: "normal",
        text,
        lipsyncs: [
          { timecode: inTc, kind: "neutral", linked: true },
          { timecode: outTc, kind: "neutral", linked: true }
        ],
        textSegments: [
          { text, start: { ...inTc }, end: { ...outTc } }
        ]
      };
      this.lines.push(line);
      return this.lines.length - 1;
    }

    removeLine(index) {
      if (index < 0 || index >= this.lines.length) return;
      this.lines.splice(index, 1);
    }

    setLineText(index, value) {
      const line = this.lines[index];
      if (!line) return;
      line.text = value;
      if (line.textSegments.length <= 1) {
        const bounds = this.lineBoundsMs(line);
        line.textSegments = [{
          text: value,
          start: this.timecodeForPosition(bounds.startMs),
          end: this.timecodeForPosition(bounds.endMs)
        }];
      } else {
        line.textSegments[0].text = value;
        for (let i = 1; i < line.textSegments.length; i++) {
          line.textSegments[i].text = "";
        }
      }
    }

    setSegmentText(lineIndex, firstSeg, segCount, value) {
      const line = this.lines[lineIndex];
      if (!line) return;
      if (!line.textSegments.length || firstSeg >= line.textSegments.length) {
        this.setLineText(lineIndex, value);
        return;
      }
      line.textSegments[firstSeg].text = value;
      for (let i = 1; i < segCount && (firstSeg + i) < line.textSegments.length; i++) {
        line.textSegments[firstSeg + i].text = "";
      }
      line.text = line.textSegments.map((s) => s.text).filter(Boolean).join(" ");
    }

    setLipsyncTimecode(lineIndex, signIndex, targetMs) {
      const line = this.lines[lineIndex];
      if (!line || signIndex < 0 || signIndex >= line.lipsyncs.length) return;
      const newTc = this.timecodeForPosition(targetMs);
      line.lipsyncs[signIndex].timecode = newTc;
      // Rebuild segment boundaries from lipsyncs
      for (let i = 0; i < line.textSegments.length; i++) {
        if (line.lipsyncs[i]) line.textSegments[i].start = { ...line.lipsyncs[i].timecode };
        if (line.lipsyncs[i + 1]) line.textSegments[i].end = { ...line.lipsyncs[i + 1].timecode };
      }
    }

    splitLineAt(lineIndex, splitMs) {
      const line = this.lines[lineIndex];
      if (!line) return false;
      const bounds = this.lineBoundsMs(line);
      if (splitMs <= bounds.startMs + 80 || splitMs >= bounds.endMs - 80) return false;
      const splitTc = this.timecodeForPosition(splitMs);

      // Insert lipsync mark in sorted order and split text evenly or at space
      const rawText = line.text || "";
      let splitCharIdx = Math.floor(rawText.length / 2);
      if (rawText.includes(" ")) {
        let bestDist = Infinity;
        for (let i = 0; i < rawText.length; i++) {
          if (rawText[i] === " ") {
            const d = Math.abs(i - splitCharIdx);
            if (d < bestDist) {
              bestDist = d;
              splitCharIdx = i;
            }
          }
        }
      }
      const leftText = rawText.slice(0, splitCharIdx).trim();
      const rightText = rawText.slice(splitCharIdx).trim();

      const inTc = line.lipsyncs[0] ? { ...line.lipsyncs[0].timecode } : this.timecodeForPosition(bounds.startMs);
      const outTc = line.lipsyncs[line.lipsyncs.length - 1]
        ? { ...line.lipsyncs[line.lipsyncs.length - 1].timecode }
        : this.timecodeForPosition(bounds.endMs);

      line.lipsyncs = [
        { timecode: inTc, kind: "neutral", linked: true },
        { timecode: splitTc, kind: "neutral", linked: true },
        { timecode: outTc, kind: "neutral", linked: true }
      ];
      line.textSegments = [
        { text: leftText, start: { ...inTc }, end: { ...splitTc } },
        { text: rightText, start: { ...splitTc }, end: { ...outTc } }
      ];
      line.text = [leftText, rightText].filter(Boolean).join(" ");
      return true;
    }

    addShotMarker(ms) {
      const tc = this.timecodeForPosition(ms);
      const targetFrames = timecodeToFrames(tc, this.fps);
      const duplicate = this.markers.some(
        (m) => m.kind === "shot" && Math.abs(timecodeToFrames(m.timecode, this.fps) - targetFrames) <= 1
      );
      if (duplicate) return false;
      this.markers.push({ kind: "shot", timecode: tc });
      return true;
    }

    removeMarker(index) {
      if (index >= 0 && index < this.markers.length) {
        this.markers.splice(index, 1);
      }
    }

    shiftAllTimecodes(frameDelta) {
      if (!frameDelta) return;
      for (const line of this.lines) {
        for (const s of line.lipsyncs) {
          const f = Math.max(0, timecodeToFrames(s.timecode, this.fps) + frameDelta);
          s.timecode = framesToTimecode(f, this.fps);
        }
        for (const seg of line.textSegments) {
          if (seg.start) seg.start = framesToTimecode(Math.max(0, timecodeToFrames(seg.start, this.fps) + frameDelta), this.fps);
          if (seg.end) seg.end = framesToTimecode(Math.max(0, timecodeToFrames(seg.end, this.fps) + frameDelta), this.fps);
        }
      }
      for (const m of this.markers) {
        const f = Math.max(0, timecodeToFrames(m.timecode, this.fps) + frameDelta);
        m.timecode = framesToTimecode(f, this.fps);
      }
    }

    validate() {
      const issues = [];
      const roleIds = new Set(this.roles.map((r) => r.id));
      if (this.roles.length === 0) {
        issues.push({ severity: "warning", message: "Aucun rôle défini dans le document." });
      }
      this.lines.forEach((line, idx) => {
        const num = idx + 1;
        if (!line.roleId || !roleIds.has(line.roleId)) {
          issues.push({ severity: "warning", message: `Réplique #${num} : rôle inconnu ou non assigné.` });
        }
        if (line.lipsyncs.length < 2) {
          issues.push({ severity: "warning", message: `Réplique #${num} : moins de 2 repères temporels (entrée/sortie).` });
        } else {
          for (let i = 1; i < line.lipsyncs.length; i++) {
            const prev = timecodeToFrames(line.lipsyncs[i - 1].timecode, this.fps);
            const curr = timecodeToFrames(line.lipsyncs[i].timecode, this.fps);
            if (curr < prev) {
              issues.push({ severity: "error", message: `Réplique #${num} : timecodes non ordonnés (sortie avant entrée).` });
              break;
            }
          }
        }
        if (!line.text || !line.text.trim()) {
          issues.push({ severity: "warning", message: `Réplique #${num} : texte vide.` });
        }
      });
      return issues;
    }

    toXml() {
      const linesOut = [];
      linesOut.push(`<?xml version="1.0" encoding="UTF-8"?>`);
      linesOut.push(`<detx copyright="Chinkel S.A.">`);
      linesOut.push(`  <header>`);
      linesOut.push(`    <cappella version="1.0"/>`);
      if (this.videoPath || timecodeToFrames(this.videoStart, this.fps) > 0) {
        linesOut.push(`    <videofile timestamp="${formatTimecode(this.videoStart)}">${escapeXml(this.videoPath)}</videofile>`);
      }
      linesOut.push(`  </header>`);
      linesOut.push(`  <roles>`);
      for (const r of this.roles) {
        linesOut.push(
          `    <role id="${escapeXml(r.id)}" name="${escapeXml(r.name)}" gender="${escapeXml(r.gender || "neutral")}" color="${escapeXml(r.color || "#60A5FA")}" description="${escapeXml(r.description || "")}"/>`
        );
      }
      linesOut.push(`  </roles>`);
      linesOut.push(`  <body>`);
      linesOut.push(`    <rythmo fps="${this.fps}">`);

      for (const line of this.lines) {
        linesOut.push(
          `      <line role="${escapeXml(line.roleId)}" track="${line.track}" voice="${escapeXml(line.voice || "on")}" type="${escapeXml(line.kind || "normal")}">`
        );
        if (line.textSegments.length > 0 && line.lipsyncs.length >= 2) {
          for (let i = 0; i < line.lipsyncs.length; i++) {
            const s = line.lipsyncs[i];
            linesOut.push(
              `        <lipsync timecode="${formatTimecode(s.timecode)}" type="${escapeXml(s.kind || "neutral")}" link="${s.linked === false ? "off" : "on"}"/>`
            );
            if (i < line.textSegments.length) {
              linesOut.push(`        <text>${escapeXml(line.textSegments[i].text)}</text>`);
            }
          }
        } else {
          for (const s of line.lipsyncs) {
            linesOut.push(
              `        <lipsync timecode="${formatTimecode(s.timecode)}" type="${escapeXml(s.kind || "neutral")}" link="${s.linked === false ? "off" : "on"}"/>`
            );
          }
          if (line.text) {
            linesOut.push(`        <text>${escapeXml(line.text)}</text>`);
          }
        }
        linesOut.push(`      </line>`);
      }

      for (const m of this.markers) {
        linesOut.push(`      <${escapeXml(m.kind || "shot")} timecode="${formatTimecode(m.timecode)}"/>`);
      }

      linesOut.push(`    </rythmo>`);
      linesOut.push(`  </body>`);
      linesOut.push(`</detx>`);
      return linesOut.join("\n") + "\n";
    }

    static fromXml(xmlStr) {
      const parser = new DOMParser();
      const xml = parser.parseFromString(xmlStr, "application/xml");
      const err = xml.querySelector("parsererror");
      if (err) {
        throw new Error("Fichier XML / DetX invalide.");
      }

      const fpsNode = xml.querySelector("[fps]");
      const parsedFps = fpsNode ? parseInt(fpsNode.getAttribute("fps"), 10) : 25;
      const doc = new DetxDocument(Number.isFinite(parsedFps) && parsedFps > 0 ? parsedFps : 25);

      const videoFileEl = xml.querySelector("header > videofile");
      if (videoFileEl) {
        const ts = videoFileEl.getAttribute("timestamp");
        if (ts) doc.videoStart = parseTimecode(ts);
        doc.videoPath = (videoFileEl.textContent || "").trim();
      }

      const roleEls = xml.querySelectorAll("roles > role");
      if (roleEls.length > 0) {
        doc.roles = [];
        roleEls.forEach((el, idx) => {
          doc.roles.push({
            id: el.getAttribute("id") || `role_${idx + 1}`,
            name: el.getAttribute("name") || `Rôle ${idx + 1}`,
            gender: el.getAttribute("gender") || "neutral",
            color: el.getAttribute("color") || DEFAULT_ROLE_COLORS[idx % DEFAULT_ROLE_COLORS.length],
            description: el.getAttribute("description") || ""
          });
        });
        doc._nextRoleSeq = doc.roles.length + 1;
      }

      const lineEls = xml.querySelectorAll("body line");
      lineEls.forEach((el) => {
        const roleId = el.getAttribute("role") || "";
        const trackRaw = parseInt(el.getAttribute("track") || "0", 10);
        const track = Number.isFinite(trackRaw) ? clamp(trackRaw, 0, 3) : 0;
        const voice = el.getAttribute("voice") || "on";
        const kind = el.getAttribute("type") || "normal";

        const lipsyncs = [];
        const textSegments = [];
        let prevSign = null;

        Array.from(el.children).forEach((child) => {
          const tag = child.localName || child.nodeName;
          if (tag === "lipsync") {
            const tcStr = child.getAttribute("timecode");
            if (tcStr) {
              const tc = parseTimecode(tcStr);
              lipsyncs.push({
                timecode: tc,
                kind: child.getAttribute("type") || "neutral",
                linked: child.getAttribute("link") !== "off"
              });
              prevSign = tc;
            }
          } else if (tag === "text") {
            const txt = child.textContent || "";
            textSegments.push({
              text: txt,
              start: prevSign ? { ...prevSign } : null,
              end: null
            });
          }
        });

        // Link end timecodes for segments
        let segIdx = 0;
        let seenFirstSign = false;
        Array.from(el.children).forEach((child) => {
          const tag = child.localName || child.nodeName;
          if (tag === "lipsync" && child.getAttribute("timecode")) {
            const tc = parseTimecode(child.getAttribute("timecode"));
            if (seenFirstSign && segIdx > 0 && textSegments[segIdx - 1] && !textSegments[segIdx - 1].end) {
              textSegments[segIdx - 1].end = tc;
            }
            seenFirstSign = true;
          } else if (tag === "text") {
            segIdx++;
          }
        });

        for (const seg of textSegments) {
          if (!seg.start) seg.start = seg.end ? { ...seg.end } : { hours: 0, minutes: 0, seconds: 0, frames: 0 };
          if (!seg.end) seg.end = { ...seg.start };
        }

        const fullText = textSegments.map((s) => s.text).filter(Boolean).join(" ");
        doc.lines.push({
          roleId,
          track,
          voice,
          kind,
          text: fullText,
          lipsyncs,
          textSegments
        });
      });

      xml.querySelectorAll("body shot, body loop").forEach((el) => {
        const tcStr = el.getAttribute("timecode");
        if (tcStr) {
          doc.markers.push({
            kind: el.localName || el.nodeName,
            timecode: parseTimecode(tcStr)
          });
        }
      });

      return doc;
    }
  }

  window.RythmoDetx = {
    DetxDocument,
    parseTimecode,
    formatTimecode,
    timecodeToFrames,
    framesToTimecode,
    timecodeToMs,
    msToTimecode,
    formatMsAsTimecode,
    DEFAULT_ROLE_COLORS
  };
})();
