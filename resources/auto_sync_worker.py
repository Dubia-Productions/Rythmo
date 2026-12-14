import os

os.environ.setdefault("CT2_VERBOSE", "-1")
os.environ.setdefault("HF_HUB_DISABLE_PROGRESS_BARS", "1")
os.environ.setdefault("HF_HUB_VERBOSITY", "error")
os.environ.setdefault("TOKENIZERS_PARALLELISM", "false")

import argparse
import json
import math
import re
import sys
import warnings
import wave
from pathlib import Path

warnings.filterwarnings("ignore")


def emit_progress(permille: int, message: str) -> None:
    p = max(0, min(1000, int(permille)))
    print(f"RYTHMO_PROGRESS:{p}:{message}", flush=True)


HALLUCINATION_PATTERNS = [
    re.compile(r"^\s*(?:subtitles?\s+by|captioned\s+by|translated\s+by|amara\.org|sous-titres?\s+r[ée]alis[ée]s)", re.I),
    re.compile(r"^\s*(?:thank\s+you\s+for\s+watching|thanks\s+for\s+watching|please\s+subscribe)\s*[.!]*\s*$", re.I),
    re.compile(r"^[\s♪♫♬♩.,!?\-—…()\[\]]+$"),
]


def is_hallucinated_text(text: str) -> bool:
    t = text.strip()
    if not t:
        return True
    for pat in HALLUCINATION_PATTERNS:
        if pat.search(t):
            return True
    return False


def load_audio_and_vocal_features(wav_path: Path, hop_ms: int = 10):
    """
    Decode 16kHz mono PCM WAV and compute 10ms-resolution vocal features:
    1) STFT harmonic speech-band energy (160Hz - 3800Hz) with stationary BGM/noise subtraction
    2) Positive spectral flux (consonant/vowel attack detector)
    """
    with wave.open(str(wav_path), "rb") as wf:
        sr = wf.getframerate()
        n_channels = wf.getnchannels()
        sampwidth = wf.getsampwidth()
        n_frames = wf.getnframes()
        raw = wf.readframes(n_frames)

    import numpy as np

    if sampwidth == 2:
        samples = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0
    elif sampwidth == 4:
        samples = np.frombuffer(raw, dtype=np.int32).astype(np.float32) / 2147483648.0
    else:
        samples = np.zeros(max(1, sr), dtype=np.float32)

    if n_channels > 1:
        samples = samples.reshape(-1, n_channels).mean(axis=1)
    samples = np.ascontiguousarray(samples, dtype=np.float32)
    duration_s = len(samples) / float(max(1, sr))

    hop = max(1, int(round(sr * hop_ms / 1000.0)))  # 160 samples = 10ms @ 16kHz
    win = hop * 4  # 640 samples = 40ms Hann window
    if len(samples) < win:
        return samples, np.zeros(2, dtype=np.float32), np.zeros(2, dtype=np.float32), hop_ms, duration_s

    # Frame the signal with 10ms hop for STFT vocal-band extraction
    pad = win // 2
    padded = np.pad(samples, (pad, pad), mode="reflect")
    n_hops = max(1, 1 + (len(padded) - win) // hop)
    shape = (n_hops, win)
    strides = (padded.strides[0] * hop, padded.strides[0])
    frames = np.lib.stride_tricks.as_strided(padded, shape=shape, strides=strides)
    window = np.hanning(win).astype(np.float32)
    spec = np.abs(np.fft.rfft(frames * window, axis=1)).astype(np.float32)

    freqs = np.fft.rfftfreq(win, d=1.0 / sr)
    # Core human speech formants & fundamental harmonics: 150 Hz .. 3800 Hz
    voice_mask = (freqs >= 150.0) & (freqs <= 3800.0)
    sub_bass_mask = freqs < 110.0

    voice_spec = spec[:, voice_mask]
    # Subtract local stationary background music / hum floor per frequency bin (1.6s rolling minimum-percentile approximation)
    # Using blockwise 20th-percentile subtraction (fast O(N) vector ops)
    block = 160  # 1.6s in 10ms frames
    denoised = np.empty_like(voice_spec)
    for start in range(0, n_hops, block):
        end = min(n_hops, start + block)
        ctx_lo = max(0, start - block // 2)
        ctx_hi = min(n_hops, end + block // 2)
        floor = np.percentile(voice_spec[ctx_lo:ctx_hi], 22, axis=0, keepdims=True)
        denoised[start:end] = np.maximum(0.0, voice_spec[start:end] - 1.15 * floor)

    vocal_energy = np.sqrt(np.mean(denoised * denoised, axis=1) + 1e-12).astype(np.float32)

    # Penalize pure low-frequency explosions/impacts where sub-bass dominates speech formants
    if np.any(sub_bass_mask):
        bass_energy = np.sqrt(np.mean(spec[:, sub_bass_mask] ** 2, axis=1) + 1e-12).astype(np.float32)
        ratio = vocal_energy / (vocal_energy + 0.35 * bass_energy + 1e-9)
        vocal_energy = vocal_energy * ratio

    # Positive spectral flux captures crisp consonant/vowel attacks (phoneme onset)
    diff = np.zeros_like(denoised)
    diff[1:] = np.maximum(0.0, denoised[1:] - denoised[:-1])
    spectral_flux = np.mean(diff, axis=1).astype(np.float32)

    return samples, vocal_energy, spectral_flux, hop_ms, duration_s


def compute_neural_vad_10ms(audio_samples, n_hops: int, hop_ms: int = 10):
    """
    Evaluate faster-whisper's bundled Silero Neural VAD ONNX model at 32ms chunks (512 samples @ 16kHz)
    and interpolate onto our exact 10ms timeline. Distinguishes human voice from music/SFX!
    """
    import numpy as np

    if audio_samples is None or len(audio_samples) < 512:
        return np.ones(max(1, n_hops), dtype=np.float32) * 0.5

    try:
        from faster_whisper.vad import get_vad_model

        vad_model = get_vad_model()
        chunk_size = 512  # 32ms @ 16kHz
        rem = len(audio_samples) % chunk_size
        padded = np.pad(audio_samples, (0, chunk_size - rem)) if rem else audio_samples
        raw_probs = vad_model(padded)
        probs = np.asarray(raw_probs, dtype=np.float32).reshape(-1)
        if len(probs) < 2:
            return np.ones(max(1, n_hops), dtype=np.float32) * 0.5

        # Center of chunk k is (k + 0.5) * 32ms
        src_times_ms = (np.arange(len(probs), dtype=np.float32) + 0.5) * 32.0
        dst_times_ms = np.arange(n_hops, dtype=np.float32) * float(hop_ms)
        vad_10ms = np.interp(dst_times_ms, src_times_ms, probs).astype(np.float32)
        return np.clip(vad_10ms, 0.0, 1.0)
    except Exception:
        return None


def compute_joint_voice_score(vocal_energy, vad_10ms):
    """Combine Neural Silero VAD speech probability with denoised vocal formant energy."""
    import numpy as np

    n = len(vocal_energy)
    if n == 0:
        return np.zeros(1, dtype=np.float32)

    p95 = float(np.percentile(vocal_energy, 95)) if n > 4 else float(np.max(vocal_energy))
    norm_e = np.clip(vocal_energy / max(1e-5, p95), 0.0, 1.5)
    # Soft compression so quiet whispers still register when neural VAD is confident
    compressed_e = np.power(norm_e, 0.45).astype(np.float32)

    if vad_10ms is not None and len(vad_10ms) == n:
        # Neural VAD gates out music/SFX while formant energy sharpens sub-32ms edges to 10ms!
        return (vad_10ms * (0.30 + 0.70 * compressed_e)).astype(np.float32)
    return compressed_e


def tighten_word_or_phrase_bounds_ms(
    raw_start_ms: float,
    raw_end_ms: float,
    prev_limit_ms: float,
    next_limit_ms: float,
    voice_score,
    vad_10ms,
    vocal_energy,
    spectral_flux,
    hop_ms: int = 10,
):
    """
    Pinpoint exact speech onset and offset at 10ms resolution (~1/4 video frame):
    - Strips leading VAD padding / background music before first phoneme attack
    - Strips trailing reverb / BGM tail after final phoneme closure
    """
    import numpy as np

    n = len(voice_score)
    if n < 4 or raw_end_ms <= raw_start_ms:
        s = int(max(prev_limit_ms, round(raw_start_ms)))
        e = int(max(s + 90, min(next_limit_ms, round(raw_end_ms))))
        return s, e

    # Core window inside Whisper's candidate interval
    c_lo = max(0, min(n - 1, int(round(raw_start_ms / hop_ms))))
    c_hi = max(c_lo + 1, min(n, int(round(raw_end_ms / hop_ms))))
    core_scores = voice_score[c_lo:c_hi]
    core_energy = vocal_energy[c_lo:c_hi]
    peak_score = float(np.percentile(core_scores, 88)) if len(core_scores) > 0 else 0.5
    peak_energy = float(np.percentile(core_energy, 88)) if len(core_energy) > 0 else 0.05

    # Adaptive thresholds anchored to this specific utterance's vocal intensity
    onset_score_thr = max(0.22, min(0.48, 0.36 * peak_score))
    offset_score_thr = max(0.18, min(0.42, 0.30 * peak_score))
    energy_onset_thr = max(1e-4, 0.18 * peak_energy)
    energy_offset_thr = max(1e-4, 0.14 * peak_energy)

    # 1. ONSET SEARCH: scan from (raw_start - 70ms) up to (raw_end - 60ms)
    s_lo = max(0, int(round(max(prev_limit_ms, raw_start_ms - 70.0) / hop_ms)))
    s_hi = min(n - 2, int(round(max(raw_start_ms, raw_end_ms - 60.0) / hop_ms)))

    onset_idx = c_lo
    if s_hi > s_lo:
        found = False
        for i in range(s_lo, s_hi + 1):
            vad_ok = True if vad_10ms is None else (vad_10ms[i] >= 0.34 or vad_10ms[min(n - 1, i + 1)] >= 0.42)
            if vad_ok and voice_score[i] >= onset_score_thr and vocal_energy[i] >= energy_onset_thr:
                # Walk back at most 2 hops (20ms) if spectral_flux shows an unvoiced consonant burst (t/k/p/s/f)
                back = i
                for b in range(i - 1, max(s_lo, i - 3) - 1, -1):
                    if spectral_flux[b] >= 0.35 * max(1e-6, spectral_flux[i]) and vocal_energy[b] >= 0.08 * peak_energy:
                        back = b
                    else:
                        break
                onset_idx = back
                found = True
                break
        if not found:
            onset_idx = c_lo

    snapped_start = max(int(round(prev_limit_ms)), onset_idx * hop_ms - 10)

    # 2. OFFSET SEARCH: scan backward from (raw_end + 60ms) down to (snapped_start + 70ms)
    e_hi = min(n - 1, int(round(min(next_limit_ms, raw_end_ms + 60.0) / hop_ms)))
    e_lo = max(0, int(round((snapped_start + 70) / hop_ms)))

    offset_idx = min(n - 1, max(e_lo, c_hi - 1))
    if e_hi > e_lo:
        found_end = False
        for i in range(e_hi, e_lo - 1, -1):
            vad_ok = True if vad_10ms is None else (vad_10ms[i] >= 0.30)
            if vad_ok and voice_score[i] >= offset_score_thr and vocal_energy[i] >= energy_offset_thr:
                offset_idx = i
                found_end = True
                break
        if not found_end:
            offset_idx = min(e_hi, max(e_lo, c_hi - 1))

    # +15ms natural glottal closure (< 1 frame @ 60fps, ~0.4 frame @ 25fps)
    snapped_end = min(int(round(next_limit_ms)), max(snapped_start + 90, offset_idx * hop_ms + 15))
    return int(snapped_start), int(snapped_end)


def split_words_into_utterances(words, voice_score, vad_10ms, hop_ms: int = 10):
    """
    Split a stream of source-language words into crisp dubbing utterances whenever:
    - True acoustic/neural silence >= 160ms occurs between two words, OR
    - Sentence-ending punctuation occurs with any audible pause >= 75ms, OR
    - Utterance exceeds comfortable reading length on the Rythmo band.
    """
    import numpy as np

    if not words:
        return []

    utterances = []
    cur = []
    n_frames = len(voice_score)

    for idx, w in enumerate(words):
        cur.append(w)
        if idx + 1 >= len(words):
            utterances.append(cur)
            cur = []
            break

        nxt = words[idx + 1]
        gap_s = nxt["start"] - w["end"]
        gap_ms = gap_s * 1000.0
        cur_dur_ms = (w["end"] - cur[0]["start"]) * 1000.0
        cur_chars = sum(len(x["word"]) for x in cur)
        txt = w["word"].rstrip()
        ends_sentence = bool(txt and txt[-1] in ".?!。？！…")
        ends_clause = bool(txt and txt[-1] in ",;:、，；—")

        # Measure real neural/vocal silence between w["end"] and nxt["start"]!
        # Even if Whisper placed w["end"] touching nxt["start"], check if there is a >=150ms valley of silence!
        valley_silence_ms = 0.0
        g_lo = max(0, min(n_frames - 1, int(round((w["end"] * 1000.0 - 40.0) / hop_ms))))
        g_hi = max(g_lo + 1, min(n_frames, int(round((nxt["start"] * 1000.0 + 40.0) / hop_ms))))
        if g_hi - g_lo >= 4:
            if vad_10ms is not None:
                quiet_hops = int(np.sum(vad_10ms[g_lo:g_hi] < 0.26))
            else:
                quiet_hops = int(np.sum(voice_score[g_lo:g_hi] < 0.18))
            valley_silence_ms = float(quiet_hops * hop_ms)

        effective_silence_ms = max(gap_ms, valley_silence_ms)

        should_break = False
        if effective_silence_ms >= 210.0:
            should_break = True
        elif ends_sentence and (effective_silence_ms >= 65.0 or cur_dur_ms >= 1300.0):
            should_break = True
        elif ends_clause and effective_silence_ms >= 135.0 and cur_dur_ms >= 1800.0:
            should_break = True
        elif cur_dur_ms >= 5400.0 or cur_chars >= 78:
            should_break = True

        if should_break:
            utterances.append(cur)
            cur = []

    if cur:
        utterances.append(cur)
    return utterances


def split_english_clauses(text: str):
    cleaned = re.sub(r"\s+", " ", text).strip()
    if not cleaned:
        return []
    parts = re.split(r"(?<=[,;:.?!—])\s+", cleaned)
    merged = []
    for p in parts:
        p = p.strip()
        if not p:
            continue
        if merged and (len(merged[-1].split()) < 2 or len(p.split()) < 2):
            merged[-1] = merged[-1] + " " + p
        else:
            merged.append(p)
    return merged if merged else [cleaned]


def load_whisper_ct2(repo_id: str, model_dir: Path):
    from faster_whisper import WhisperModel

    cpu_threads = max(2, min(8, os.cpu_count() or 4))
    try:
        import torch
        if torch.cuda.is_available():
            try:
                return WhisperModel(repo_id, device="cuda", compute_type="float16", download_root=str(model_dir))
            except Exception:
                pass
    except Exception:
        pass

    return WhisperModel(
        repo_id,
        device="cpu",
        compute_type="int8",
        cpu_threads=cpu_threads,
        download_root=str(model_dir),
    )


def run_precision_two_pass_faster_whisper(
    audio_samples,
    voice_score,
    vad_10ms,
    vocal_energy,
    spectral_flux,
    hop_ms: int,
    model_dir: Path,
    profile: str,
    mode: str,
    source_lang: str,
    duration_s: float,
):
    """
    Studio Two-Pass Sync Architecture:
    - Pass 1 ALWAYS runs `task="transcribe"` with `word_timestamps=True` using a high-resolution
      acoustic model (`large-v3-turbo` 128-mel encoder by default!) + 10ms Neural VAD & Formant
      edge trimming -> locks exact phoneme start & end for every single utterance.
    - Pass 2 (only when mode == "english" and source language != "en") translates each locked
      utterance audio window into fluent English WITHOUT ever shifting Pass 1's exact boundaries!
    """
    timing_repo_map = {
        "small": "Systran/faster-whisper-small",
        "turbo-precise": "mobiuslabsgmbh/faster-whisper-large-v3-turbo",
        "medium": "Systran/faster-whisper-medium",
        "large-v3": "Systran/faster-whisper-large-v3",
    }
    translate_repo_map = {
        "small": "Systran/faster-whisper-small",
        "turbo-precise": "Systran/faster-whisper-medium",
        "medium": "Systran/faster-whisper-medium",
        "large-v3": "Systran/faster-whisper-large-v3",
    }

    timing_repo = timing_repo_map.get(profile, "mobiuslabsgmbh/faster-whisper-large-v3-turbo")
    emit_progress(90, f"Chargement du modèle d’alignement acoustique ({profile})…")
    try:
        timing_model = load_whisper_ct2(timing_repo, model_dir)
    except Exception:
        # Fallback if turbo repo mirror is unreachable
        timing_repo = "Systran/faster-whisper-medium"
        timing_model = load_whisper_ct2(timing_repo, model_dir)

    lang_arg = None if source_lang in ("", "auto") else source_lang
    detected_lang = lang_arg or "en"
    if lang_arg is None:
        emit_progress(150, "Détection automatique de la langue parlée…")
        probe = audio_samples[: 16000 * 45] if len(audio_samples) > 16000 * 45 else audio_samples
        _, det_info = timing_model.transcribe(probe, task="transcribe", beam_size=1, vad_filter=True)
        detected_lang = det_info.language or "en"

    need_translation_pass = (mode == "english" and detected_lang != "en")
    pass1_weight = 520.0 if need_translation_pass else 740.0
    emit_progress(190, f"Passe 1 · Détection au phonème près ({detected_lang.upper()})…")

    segments_iter, _ = timing_model.transcribe(
        audio_samples,
        language=detected_lang,
        task="transcribe",
        beam_size=5,
        best_of=5,
        temperature=(0.0, 0.2),
        condition_on_previous_text=False,
        word_timestamps=True,
        hallucination_silence_threshold=0.35,
        vad_filter=True,
        vad_parameters={
            "threshold": 0.48,
            "min_speech_duration_ms": 90,
            "min_silence_duration_ms": 120,
            "speech_pad_ms": 40,
        },
    )

    words = []
    total_dur = max(1.0, duration_s)
    for seg in segments_iter:
        if (getattr(seg, "no_speech_prob", 0.0) or 0.0) > 0.78:
            continue
        seg_text = (seg.text or "").strip()
        if is_hallucinated_text(seg_text):
            continue

        pct = 190 + int(min(pass1_weight, (float(seg.end) / total_dur) * pass1_weight))
        emit_progress(pct, f"Calage temporel précis ({detected_lang.upper()}) · {int(seg.end)}s / {int(round(total_dur))}s")

        if getattr(seg, "words", None):
            for w in seg.words:
                w_txt = w.word or ""
                if not w_txt.strip():
                    continue
                if (getattr(w, "probability", 1.0) or 1.0) < 0.08 and len(w_txt.strip()) <= 1:
                    continue
                ws = float(w.start)
                we = float(max(ws + 0.03, w.end))
                words.append({"word": w_txt, "start": ws, "end": we})

    duration_ms = max(200, int(round(duration_s * 1000.0)))
    utterances = split_words_into_utterances(words, voice_score, vad_10ms, hop_ms=hop_ms)

    # Lock exact 10ms onset/offset for EVERY utterance using Neural VAD + STFT Formant Attack/Decay
    locked_items = []
    prev_end_ms = 0
    for idx, utt_words in enumerate(utterances):
        src_text = re.sub(r"\s+", " ", "".join(x["word"] for x in utt_words)).strip()
        if is_hallucinated_text(src_text):
            continue

        next_raw_start_ms = (
            utterances[idx + 1][0]["start"] * 1000.0
            if idx + 1 < len(utterances)
            else float(duration_ms)
        )
        raw_s_ms = utt_words[0]["start"] * 1000.0
        raw_e_ms = max(raw_s_ms + 90.0, utt_words[-1]["end"] * 1000.0)

        s_ms, e_ms = tighten_word_or_phrase_bounds_ms(
            raw_s_ms,
            raw_e_ms,
            float(prev_end_ms),
            max(float(prev_end_ms + 100), next_raw_start_ms + 30.0),
            voice_score,
            vad_10ms,
            vocal_energy,
            spectral_flux,
            hop_ms=hop_ms,
        )
        # Drop phantom micro-noises where neural VAD says there is zero speech
        h0 = max(0, min(len(voice_score) - 1, s_ms // hop_ms))
        h1 = max(h0 + 1, min(len(voice_score), e_ms // hop_ms))
        if vad_10ms is not None and float(max(vad_10ms[h0:h1])) < 0.25:
            continue

        prev_end_ms = e_ms
        locked_items.append({
            "start_ms": s_ms,
            "end_ms": e_ms,
            "src_text": src_text,
            "words": utt_words,
        })

    # Pass 2: If translating non-English -> English, translate each locked utterance window!
    if need_translation_pass and locked_items:
        trans_repo = translate_repo_map.get(profile, "Systran/faster-whisper-medium")
        if trans_repo == timing_repo:
            trans_model = timing_model
        else:
            # Release Pass 1 model before loading Pass 2 model to keep RAM low on 8GB machines!
            del timing_model
            emit_progress(730, f"Passe 2 · Chargement du traducteur anglais ({trans_repo.split('-')[-1]})…")
            trans_model = load_whisper_ct2(trans_repo, model_dir)

        sr = 16000
        n_items = len(locked_items)
        for i, item in enumerate(locked_items):
            pct = 750 + int(((i + 1) / max(1, n_items)) * 220.0)
            emit_progress(pct, f"Traduction anglaise verrouillée au timecode · {i + 1}/{n_items}")

            # Extract tight audio window around the locked utterance (+140ms context margin for decoder grammar)
            pad_s = max(0, int(round((item["start_ms"] - 140) * sr / 1000.0)))
            pad_e = min(len(audio_samples), int(round((item["end_ms"] + 160) * sr / 1000.0)))
            clip = audio_samples[pad_s:pad_e]
            if len(clip) < 800:
                item["final_text"] = item["src_text"]
                continue

            t_segs, _ = trans_model.transcribe(
                clip,
                language=detected_lang,
                task="translate",
                beam_size=5,
                best_of=5,
                temperature=(0.0, 0.2),
                condition_on_previous_text=False,
                vad_filter=False,
            )
            translated = " ".join((s.text or "").strip() for s in t_segs).strip()
            translated = re.sub(r"\s+", " ", translated)
            item["final_text"] = translated if (translated and not is_hallucinated_text(translated)) else item["src_text"]
    else:
        for item in locked_items:
            item["final_text"] = item["src_text"]

    # Build final cues + internal multi-clause rhythmic segments locked to [start_ms, end_ms]
    cues = []
    for item in locked_items:
        s_ms = item["start_ms"]
        e_ms = item["end_ms"]
        text = item["final_text"].strip()
        if not text or is_hallucinated_text(text):
            continue

        segments = []
        if not need_translation_pass:
            # Native / original-language words: place internal articulation marks at real clause pauses
            lw = item["words"]
            sub_groups = []
            sub_cur = []
            for wi, w in enumerate(lw):
                sub_cur.append(w)
                if wi + 1 < len(lw):
                    wn = lw[wi + 1]
                    w_gap = (wn["start"] - w["end"]) * 1000.0
                    w_txt = w["word"].rstrip()
                    clause_punc = bool(w_txt and w_txt[-1] in ",;:—")
                    if len(sub_cur) >= 2 and (len(lw) - wi - 1) >= 2 and (w_gap >= 115.0 or (clause_punc and w_gap >= 45.0)):
                        sub_groups.append(sub_cur)
                        sub_cur = []
            if sub_cur:
                sub_groups.append(sub_cur)

            if len(sub_groups) >= 2 and (e_ms - s_ms) >= 850:
                cursor = s_ms
                for gi, grp in enumerate(sub_groups):
                    seg_txt = re.sub(r"\s+", " ", "".join(x["word"] for x in grp)).strip()
                    if gi + 1 < len(sub_groups):
                        raw_next = sub_groups[gi + 1][0]["start"] * 1000.0
                        cut, _ = tighten_word_or_phrase_bounds_ms(
                            raw_next, float(e_ms), float(cursor + 90), float(e_ms),
                            voice_score, vad_10ms, vocal_energy, spectral_flux, hop_ms=hop_ms
                        )
                        cut = max(cursor + 90, min(e_ms - 90 * (len(sub_groups) - gi - 1), cut))
                        segments.append({"text": seg_txt + " ", "start_ms": cursor, "end_ms": cut})
                        cursor = cut
                    else:
                        segments.append({"text": seg_txt, "start_ms": cursor, "end_ms": e_ms})
            else:
                segments.append({"text": text, "start_ms": s_ms, "end_ms": e_ms})
        else:
            # Translated English clauses mapped proportionally onto the locked [s_ms, e_ms] interval
            clauses = split_english_clauses(text)
            if len(clauses) >= 2 and (e_ms - s_ms) >= 1000:
                weights = [max(2, len(c)) for c in clauses]
                total_w = float(sum(weights))
                cursor = s_ms
                span = e_ms - s_ms
                acc = 0.0
                for ci, cl in enumerate(clauses):
                    acc += weights[ci]
                    if ci + 1 < len(clauses):
                        cut = s_ms + int(round(span * (acc / total_w)))
                        cut = max(cursor + 90, min(e_ms - 90 * (len(clauses) - ci - 1), cut))
                        segments.append({"text": cl + " ", "start_ms": cursor, "end_ms": cut})
                        cursor = cut
                    else:
                        segments.append({"text": cl, "start_ms": cursor, "end_ms": e_ms})
            else:
                segments.append({"text": text, "start_ms": s_ms, "end_ms": e_ms})

        cues.append({
            "start_ms": s_ms,
            "end_ms": e_ms,
            "text": text,
            "segments": segments,
        })

    out_lang = "en" if mode == "english" else detected_lang
    return detected_lang, out_lang, cues


def run_openai_whisper_fallback(
    audio_samples,
    wav_path: Path,
    voice_score,
    vad_10ms,
    vocal_energy,
    spectral_flux,
    hop_ms: int,
    model_dir: Path,
    profile: str,
    mode: str,
    source_lang: str,
    duration_s: float,
):
    import torch
    import whisper

    model_name = "large-v3-turbo" if profile == "turbo-precise" else profile
    device = "cuda" if torch.cuda.is_available() else "cpu"
    emit_progress(100, f"Chargement du moteur Whisper ({model_name})…")
    try:
        model = whisper.load_model(model_name, device=device, download_root=str(model_dir))
    except Exception:
        model = whisper.load_model("medium", device=device, download_root=str(model_dir))

    audio = audio_samples if audio_samples is not None else whisper.load_audio(str(wav_path))
    lang_arg = None if source_lang in ("", "auto") else source_lang
    detected_lang = lang_arg
    if detected_lang is None:
        audio_trim = whisper.pad_or_trim(audio)
        mel = whisper.log_mel_spectrogram(audio_trim, n_mels=model.dims.n_mels).to(model.device)
        _, probs = model.detect_language(mel)
        detected_lang = max(probs, key=probs.get)

    task = "translate" if (mode == "english" and detected_lang != "en") else "transcribe"
    use_words = (task == "transcribe")
    result = model.transcribe(
        audio,
        language=detected_lang,
        task=task,
        condition_on_previous_text=False,
        word_timestamps=use_words,
        fp16=(device == "cuda"),
    )

    duration_ms = max(200, int(round(duration_s * 1000.0)))
    cues = []
    prev_end = 0
    for seg in result.get("segments", []):
        if seg.get("no_speech_prob", 0.0) > 0.78:
            continue
        txt = re.sub(r"\s+", " ", (seg.get("text") or "").strip())
        if is_hallucinated_text(txt):
            continue
        raw_s = float(seg["start"]) * 1000.0
        raw_e = max(raw_s + 90.0, float(seg["end"]) * 1000.0)
        s_ms, e_ms = tighten_word_or_phrase_bounds_ms(
            raw_s, raw_e, float(prev_end), float(duration_ms),
            voice_score, vad_10ms, vocal_energy, spectral_flux, hop_ms=hop_ms
        )
        prev_end = e_ms
        cues.append({
            "start_ms": s_ms,
            "end_ms": e_ms,
            "text": txt,
            "segments": [{"text": txt, "start_ms": s_ms, "end_ms": e_ms}],
        })

    return detected_lang, ("en" if mode == "english" else detected_lang), cues


def main() -> int:
    parser = argparse.ArgumentParser(description="Rythmo Precision Two-Pass AI Auto-Sync Worker")
    parser.add_argument("--audio", required=True, help="16kHz mono PCM16 WAV input")
    parser.add_argument("--output", required=True, help="Output JSON path")
    parser.add_argument("--model-dir", required=True, help="Directory for cached Whisper weights")
    parser.add_argument("--profile", default="turbo-precise", choices=["small", "turbo-precise", "medium", "large-v3"])
    parser.add_argument("--mode", default="english", choices=["english", "original"])
    parser.add_argument("--source-lang", default="auto")
    args = parser.parse_args()

    wav_path = Path(args.audio)
    out_path = Path(args.output)
    model_dir = Path(args.model_dir)
    model_dir.mkdir(parents=True, exist_ok=True)
    out_path.parent.mkdir(parents=True, exist_ok=True)

    emit_progress(25, "Extraction spectrale des formants vocaux (résolution 10 ms)…")
    audio_samples, vocal_energy, spectral_flux, hop_ms, duration_s = load_audio_and_vocal_features(wav_path, hop_ms=10)

    emit_progress(55, "Analyse neuronale Silero VAD (isolation voix vs musique/SFX)…")
    vad_10ms = compute_neural_vad_10ms(audio_samples, len(vocal_energy), hop_ms=hop_ms)
    voice_score = compute_joint_voice_score(vocal_energy, vad_10ms)

    try:
        import faster_whisper  # noqa: F401
        has_faster = True
    except Exception:
        has_faster = False

    if has_faster:
        src_lang, out_lang, cues = run_precision_two_pass_faster_whisper(
            audio_samples,
            voice_score,
            vad_10ms,
            vocal_energy,
            spectral_flux,
            hop_ms,
            model_dir,
            args.profile,
            args.mode,
            args.source_lang,
            duration_s,
        )
    else:
        src_lang, out_lang, cues = run_openai_whisper_fallback(
            audio_samples,
            wav_path,
            voice_score,
            vad_10ms,
            vocal_energy,
            spectral_flux,
            hop_ms,
            model_dir,
            args.profile,
            args.mode,
            args.source_lang,
            duration_s,
        )

    payload = {
        "source_language": src_lang,
        "output_language": out_lang,
        "profile": args.profile,
        "duration_ms": int(round(duration_s * 1000.0)),
        "cues": cues,
    }
    tmp_out = out_path.with_suffix(".json.tmp")
    tmp_out.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(tmp_out, out_path)
    emit_progress(1000, f"Synchronisation haute précision terminée ({len(cues)} répliques).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERREUR Auto-Sync IA : {exc}", file=sys.stderr, flush=True)
        sys.exit(1)
