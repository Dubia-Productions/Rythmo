#include "rythmo/main_window.hpp"
#include "rythmo/shot_detector.hpp"
#include "rythmo/srt.hpp"

#include <QApplication>
#include <QAudioOutput>
#include <QClipboard>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QMimeData>
#include <QItemSelectionModel>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMediaPlayer>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "rythmo/rhythm_timeline.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace rythmo {
namespace {

QString as_qstr(const std::string& value) {
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

std::string as_utf8(const QString& value) {
    return value.toUtf8().toStdString();
}

QString syncToolName(const QString& base) {
#ifdef Q_OS_WIN
    return base + QStringLiteral(".exe");
#else
    return base;
#endif
}

QString findSyncTool(const QString& base) {
    const QString name = syncToolName(base);
    const QString app_dir = QCoreApplication::applicationDirPath();
    QStringList candidates{
        QDir(app_dir).filePath(name),
        QDir(app_dir).filePath(QStringLiteral("bin/") + name)
    };
#ifdef Q_OS_MACOS
    candidates << QDir(app_dir).filePath(QStringLiteral("../Resources/bin/") + name)
               << QStringLiteral("/opt/homebrew/bin/") + name
               << QStringLiteral("/usr/local/bin/") + name
               << QStringLiteral("/opt/local/bin/") + name;
#endif
    for (const auto& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable()) return info.absoluteFilePath();
    }
    return QStandardPaths::findExecutable(name);
}

QString formatMsClock(std::int64_t ms) {
    if (ms < 0) ms = 0;
    const std::int64_t total_sec = ms / 1000;
    const int millis = static_cast<int>(ms % 1000);
    const int sec = static_cast<int>(total_sec % 60);
    const int min = static_cast<int>((total_sec / 60) % 60);
    const int hr = static_cast<int>(total_sec / 3600);
    return QStringLiteral("%1:%2:%3,%4")
        .arg(hr, 2, 10, QLatin1Char('0'))
        .arg(min, 2, 10, QLatin1Char('0'))
        .arg(sec, 2, 10, QLatin1Char('0'))
        .arg(millis, 3, 10, QLatin1Char('0'));
}

std::string ensureOrCreateRole(DetxDocument& doc, const QString& chosen_role_id, const QString& new_role_name) {
    if (!chosen_role_id.isEmpty() && chosen_role_id != QStringLiteral("__new__")) {
        return as_utf8(chosen_role_id);
    }
    const QString clean_name = new_role_name.trimmed().isEmpty()
        ? QStringLiteral("Voix")
        : new_role_name.trimmed();
    const std::string target_name = as_utf8(clean_name);
    for (const auto& r : doc.roles()) {
        if (r.name == target_name) return r.id;
    }

    static const std::array<const char*, 8> kColors = {
        "#60A5FA", "#34D399", "#F472B6", "#FBBF24",
        "#A78BFA", "#FB7185", "#38BDF8", "#FB923C"
    };
    const std::string color = kColors[doc.roles().size() % kColors.size()];
    std::string base_id = "role_1";
    for (int idx = 1; idx < 10000; ++idx) {
        std::string candidate = "role_" + std::to_string(idx);
        const bool taken = std::any_of(doc.roles().begin(), doc.roles().end(),
                                       [&](const Role& r) { return r.id == candidate; });
        if (!taken) {
            base_id = std::move(candidate);
            break;
        }
    }
    return doc.add_role(base_id, target_name, color).id;
}

std::vector<SyncLineSpec> jsonCuesToSyncLines(const QJsonArray& cues_array,
                                              const std::string& role_id,
                                              int track,
                                              int fps,
                                              const Timecode& base_offset) {
    const std::int64_t base_frames = base_offset.to_frames(fps);
    struct RawSeg {
        std::int64_t start_f{};
        std::int64_t end_f{};
        std::string text;
    };
    struct RawLine {
        std::int64_t in_f{};
        std::int64_t out_f{};
        std::vector<RawSeg> segs;
    };

    std::vector<RawLine> lines;
    lines.reserve(static_cast<std::size_t>(cues_array.size()));

    for (const auto& item : cues_array) {
        const QJsonObject obj = item.toObject();
        const QString full_text = obj.value(QStringLiteral("text")).toString().trimmed();
        if (full_text.isEmpty()) continue;

        const qint64 s_ms = std::max<qint64>(0, static_cast<qint64>(obj.value(QStringLiteral("start_ms")).toDouble()));
        const qint64 e_ms = std::max<qint64>(s_ms + 80, static_cast<qint64>(obj.value(QStringLiteral("end_ms")).toDouble()));
        const auto to_frame = [&](qint64 ms) -> std::int64_t {
            return std::max<std::int64_t>(
                0, base_frames + static_cast<std::int64_t>(std::llround(static_cast<long double>(ms) * fps / 1000.0L)));
        };

        RawLine rl;
        rl.in_f = to_frame(s_ms);
        rl.out_f = std::max<std::int64_t>(rl.in_f + 2, to_frame(e_ms));

        const QJsonArray seg_arr = obj.value(QStringLiteral("segments")).toArray();
        if (seg_arr.size() >= 2) {
            for (const auto& sv : seg_arr) {
                const QJsonObject so = sv.toObject();
                const QString st = so.value(QStringLiteral("text")).toString();
                if (st.trimmed().isEmpty()) continue;
                const qint64 ss_ms = std::max<qint64>(s_ms, static_cast<qint64>(so.value(QStringLiteral("start_ms")).toDouble()));
                const qint64 se_ms = std::max<qint64>(ss_ms + 40, static_cast<qint64>(so.value(QStringLiteral("end_ms")).toDouble()));
                rl.segs.push_back({to_frame(ss_ms), to_frame(se_ms), as_utf8(st)});
            }
        }
        if (rl.segs.empty()) {
            rl.segs.push_back({rl.in_f, rl.out_f, as_utf8(full_text)});
        }
        lines.push_back(std::move(rl));
    }

    // Prevent frame-level overlaps between consecutive cues on the target track
    for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
        auto& cur = lines[i];
        auto& nxt = lines[i + 1];
        if (cur.out_f > nxt.in_f) {
            if (nxt.in_f >= cur.in_f + 2) {
                cur.out_f = nxt.in_f;
            } else {
                nxt.in_f = cur.in_f + 2;
                if (nxt.out_f < nxt.in_f + 2) nxt.out_f = nxt.in_f + 2;
                cur.out_f = nxt.in_f;
            }
            if (!cur.segs.empty()) cur.segs.back().end_f = cur.out_f;
            if (!nxt.segs.empty()) nxt.segs.front().start_f = nxt.in_f;
        }
    }

    std::vector<SyncLineSpec> out;
    out.reserve(lines.size());
    for (auto& rl : lines) {
        if (rl.out_f <= rl.in_f || rl.segs.empty()) continue;
        SyncLineSpec spec;
        spec.role_id = role_id;
        spec.track = track;
        std::int64_t cursor = rl.in_f;
        for (std::size_t si = 0; si < rl.segs.size(); ++si) {
            const bool is_last = (si + 1 == rl.segs.size());
            std::int64_t seg_end = is_last ? rl.out_f : std::clamp(rl.segs[si].end_f, cursor + 1, rl.out_f - 1);
            if (!is_last && seg_end >= rl.out_f) seg_end = rl.out_f;
            if (seg_end <= cursor) continue;
            spec.segments.push_back({
                std::move(rl.segs[si].text),
                Timecode::from_frames(cursor, fps),
                Timecode::from_frames(seg_end, fps)
            });
            cursor = seg_end;
            if (cursor >= rl.out_f && !is_last) {
                // Append any remaining clause text to the final segment
                for (std::size_t rem = si + 1; rem < rl.segs.size(); ++rem) {
                    if (!spec.segments.back().text.empty() && spec.segments.back().text.back() != ' ' &&
                        !rl.segs[rem].text.empty() && rl.segs[rem].text.front() != ' ') {
                        spec.segments.back().text.push_back(' ');
                    }
                    spec.segments.back().text += rl.segs[rem].text;
                }
                break;
            }
        }
        if (!spec.segments.empty()) {
            spec.segments.front().start = Timecode::from_frames(rl.in_f, fps);
            spec.segments.back().end = Timecode::from_frames(rl.out_f, fps);
            out.push_back(std::move(spec));
        }
    }
    return out;
}

} // namespace

void MainWindow::importSrtSubtitles(const QString& initial_srt_path) {
    if (timeline_ && timeline_->isEditingText()) timeline_->commitOrCancelEdit(true);

    QString srt_path = initial_srt_path;
    if (srt_path.isEmpty()) {
        srt_path = QFileDialog::getOpenFileName(
            this,
            QStringLiteral("Importer des sous-titres SRT sur la Piste 1"),
            document_path_.isEmpty() ? QString{} : QFileInfo(document_path_).absolutePath(),
            QStringLiteral("Sous-titres (*.srt *.vtt);;Tous les fichiers (*.*)"));
        if (srt_path.isEmpty()) return;
    }

    QFile file(srt_path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, QStringLiteral("Import SRT impossible"),
            QStringLiteral("Impossible de lire le fichier de sous-titres :\n%1").arg(srt_path));
        return;
    }
    const QByteArray raw_bytes = file.readAll();
    file.close();

    const std::vector<SrtCue> cues = parse_srt(std::string_view(raw_bytes.constData(), static_cast<std::size_t>(raw_bytes.size())));
    if (cues.empty()) {
        QMessageBox::warning(this, QStringLiteral("Aucun sous-titre détecté"),
            QStringLiteral("Le fichier « %1 » ne contient aucune réplique SRT timée valide.")
                .arg(QFileInfo(srt_path).fileName()));
        return;
    }

    if (!document_) {
        document_ = std::make_unique<DetxDocument>(DetxDocument::create(timecode_fps_ > 0 ? timecode_fps_ : 25));
        document_path_.clear();
        video_start_ = {};
        resetUndoHistory(false);
        refreshTable();
        refreshTimeline();
    }
    showEditor();

    const int fps = document_->fps();
    std::size_t existing_track0_count = 0;
    for (const auto& ln : document_->lines()) {
        if (ln.track == 0) ++existing_track0_count;
    }
    const bool has_video_offset = video_start_.to_frames(fps) > 0;
    const bool embedded_offset = srt_uses_embedded_video_start(cues, video_start_, fps);

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Importer un SRT sur la Piste 1"));
    dialog.setMinimumWidth(480);
    dialog.setStyleSheet(styleSheet());

    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(24, 22, 24, 18);
    layout->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Importer « %1 » sur la Piste 1").arg(QFileInfo(srt_path).fileName()), &dialog);
    title->setStyleSheet(QStringLiteral("font-size: 13.5pt; font-weight: 700; color: #F4F4F6;"));
    title->setWordWrap(true);

    auto* summary = new QLabel(
        QStringLiteral("%1 répliques timées détectées (%2 -> %3) · Cadence projet : %4 i/s.")
            .arg(static_cast<qulonglong>(cues.size()))
            .arg(formatMsClock(cues.front().start_ms), formatMsClock(cues.back().end_ms))
            .arg(fps),
        &dialog);
    summary->setWordWrap(true);
    summary->setStyleSheet(QStringLiteral("color: #9A9AA4; font-size: 9.5pt;"));

    auto* card = new QFrame(&dialog);
    card->setObjectName(QStringLiteral("studioCard"));
    auto* form = new QGridLayout(card);
    form->setContentsMargins(16, 14, 16, 14);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);

    auto* role_lbl = new QLabel(QStringLiteral("Personnage (Piste 1)"), card);
    role_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
    auto* role_combo = new QComboBox(card);
    for (const auto& r : document_->roles()) {
        role_combo->addItem(as_qstr(r.name), as_qstr(r.id));
    }
    role_combo->addItem(QStringLiteral("Nouveau personnage…"), QStringLiteral("__new__"));
    if (document_->roles().empty()) {
        role_combo->setCurrentIndex(0);
    }

    auto* new_role_lbl = new QLabel(QStringLiteral("Nom du personnage"), card);
    new_role_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
    auto* new_role_edit = new QLineEdit(QStringLiteral("Voix"), card);
    new_role_edit->setPlaceholderText(QStringLiteral("Ex. Narrateur, VO, Alice…"));

    const auto sync_role_visibility = [role_combo, new_role_lbl, new_role_edit] {
        const bool is_new = role_combo->currentData().toString() == QStringLiteral("__new__");
        new_role_lbl->setVisible(is_new);
        new_role_edit->setVisible(is_new);
    };
    QObject::connect(role_combo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                     [sync_role_visibility](int) { sync_role_visibility(); });
    sync_role_visibility();

    int grid_row = 0;
    form->addWidget(role_lbl, grid_row, 0);
    form->addWidget(role_combo, grid_row, 1);
    ++grid_row;
    form->addWidget(new_role_lbl, grid_row, 0);
    form->addWidget(new_role_edit, grid_row, 1);
    ++grid_row;

    QComboBox* mode_combo = nullptr;
    if (existing_track0_count > 0) {
        auto* mode_lbl = new QLabel(QStringLiteral("Piste 1 existante (%1)").arg(static_cast<qulonglong>(existing_track0_count)), card);
        mode_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
        mode_combo = new QComboBox(card);
        mode_combo->addItem(QStringLiteral("Remplacer les répliques de la Piste 1 (Recommandé)"), true);
        mode_combo->addItem(QStringLiteral("Fusionner avec la Piste 1 existante"), false);
        form->addWidget(mode_lbl, grid_row, 0);
        form->addWidget(mode_combo, grid_row, 1);
        ++grid_row;
    }

    QComboBox* tc_combo = nullptr;
    if (has_video_offset) {
        auto* tc_lbl = new QLabel(QStringLiteral("Origine temporelle"), card);
        tc_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
        tc_combo = new QComboBox(card);
        tc_combo->addItem(
            QStringLiteral("Caler sur le début vidéo (%1)").arg(as_qstr(video_start_.format())),
            true);
        tc_combo->addItem(
            QStringLiteral("Timecode absolu du fichier SRT (00:00:00:00)"),
            false);
        tc_combo->setCurrentIndex(embedded_offset ? 1 : 0);
        form->addWidget(tc_lbl, grid_row, 0);
        form->addWidget(tc_combo, grid_row, 1);
        ++grid_row;
    }
    form->setColumnStretch(1, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Importer sur la Piste 1"));
    buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("primaryButton"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Annuler"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    layout->addWidget(title);
    layout->addWidget(summary);
    layout->addWidget(card);
    layout->addSpacing(4);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) return;

    try {
        const std::string role_id = ensureOrCreateRole(
            *document_, role_combo->currentData().toString(), new_role_edit->text());
        const bool replace_track0 = mode_combo ? mode_combo->currentData().toBool() : false;
        const bool add_video_offset = tc_combo ? tc_combo->currentData().toBool() : (!embedded_offset && has_video_offset);
        const Timecode base_tc = add_video_offset ? video_start_ : Timecode{0, 0, 0, 0};

        const auto specs = srt_cues_to_sync_lines(cues, role_id, 0, fps, base_tc);
        const std::size_t inserted = document_->add_lines_batch(specs, replace_track0, 0);

        selected_timeline_track_ = 0;
        updateTrackPills();
        if (lines_search_edit_) lines_search_edit_->clear();
        setDirty(true);
        refreshTable();
        refreshTimeline();

        if (!specs.empty() && player_ && player_->playbackState() != QMediaPlayer::PlayingState) {
            const std::int64_t first_frames = specs.front().segments.front().start.to_frames(fps) - video_start_.to_frames(fps);
            if (first_frames >= 0) {
                seekTimeline(std::max<qint64>(0, (first_frames * 1000LL) / fps));
            }
        }
        status_label_->setText(
            QStringLiteral("%1 répliques SRT importées et synchronisées sur la Piste 1.")
                .arg(static_cast<qulonglong>(inserted)));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, QStringLiteral("Import SRT impossible"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::detectShotChangesDialog() {
    if (timeline_ && timeline_->isEditingText()) timeline_->commitOrCancelEdit(true);
    if (!document_) {
        document_ = std::make_unique<DetxDocument>(DetxDocument::create(timecode_fps_ > 0 ? timecode_fps_ : 25));
        document_path_.clear();
        video_start_ = {};
        resetUndoHistory(false);
        refreshTable();
    }
    showEditor();

    if (video_path_.isEmpty() || !QFileInfo::exists(video_path_)) {
        openVideo();
        if (video_path_.isEmpty() || !QFileInfo::exists(video_path_)) return;
    }

    const QString ffmpeg = ffmpeg_path_.isEmpty() ? findSyncTool(QStringLiteral("ffmpeg")) : ffmpeg_path_;
    if (ffmpeg.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("FFmpeg introuvable"),
            QStringLiteral("FFmpeg est nécessaire pour analyser les changements de plan de la vidéo."));
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Détection intelligente des changements de plan"));
    dialog.setMinimumWidth(490);
    dialog.setStyleSheet(styleSheet());

    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(24, 22, 24, 18);
    layout->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Détection intelligente des changements de plan"), &dialog);
    title->setStyleSheet(QStringLiteral("font-size: 13.5pt; font-weight: 700; color: #F4F4F6;"));
    auto* desc = new QLabel(
        QStringLiteral("Analyse multi-critères (histogramme colorimétrique + grille spatiale anti-mouvement + filtre anti-flash) calée à l’image exacte."),
        &dialog);
    desc->setWordWrap(true);
    desc->setStyleSheet(QStringLiteral("color: #8A8A93; font-size: 9.5pt;"));

    auto* card = new QFrame(&dialog);
    card->setObjectName(QStringLiteral("studioCard"));
    auto* form = new QGridLayout(card);
    form->setContentsMargins(16, 14, 16, 14);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);

    auto* sens_lbl = new QLabel(QStringLiteral("Sensibilité"), card);
    sens_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
    auto* sens_combo = new QComboBox(card);
    sens_combo->addItem(QStringLiteral("Studio (Équilibrée - Recommandé)"), static_cast<int>(ShotSensitivity::Studio));
    sens_combo->addItem(QStringLiteral("Douce (Coupes franches uniquement)"), static_cast<int>(ShotSensitivity::Conservative));
    sens_combo->addItem(QStringLiteral("Sensible (Scènes sombres & champs-contrechamps proches)"), static_cast<int>(ShotSensitivity::High));

    auto* replace_check = new QCheckBox(QStringLiteral("Remplacer les changements de plan déjà présents"), card);
    replace_check->setChecked(true);

    form->addWidget(sens_lbl, 0, 0);
    form->addWidget(sens_combo, 0, 1);
    form->addWidget(replace_check, 1, 0, 1, 2);
    form->setColumnStretch(1, 1);

    auto* status_lbl = new QLabel(QStringLiteral("Prêt · Vidéo : %1").arg(QFileInfo(video_path_).fileName()), &dialog);
    status_lbl->setStyleSheet(QStringLiteral("color: #8A8A93; font-size: 9pt;"));
    auto* progress = new QProgressBar(&dialog);
    progress->setRange(0, 1000);
    progress->hide();

    auto* actions = new QHBoxLayout;
    auto* cancel_btn = new QPushButton(QStringLiteral("Fermer"), &dialog);
    auto* run_btn = new QPushButton(QStringLiteral("Détecter les plans"), &dialog);
    run_btn->setObjectName(QStringLiteral("primaryButton"));
    actions->addWidget(cancel_btn);
    actions->addStretch(1);
    actions->addWidget(run_btn);

    layout->addWidget(title);
    layout->addWidget(desc);
    layout->addWidget(card);
    layout->addWidget(status_lbl);
    layout->addWidget(progress);
    layout->addLayout(actions);

    QProcess proc(&dialog);
    std::unique_ptr<ShotCutAnalyzer> analyzer;
    bool cancelled = false;
    const int doc_fps = document_->fps();
    const qint64 est_total_frames = (player_ && player_->duration() > 0)
        ? std::max<qint64>(1, (player_->duration() * doc_fps) / 1000)
        : 0;

    QObject::connect(&proc, &QProcess::readyReadStandardOutput, &dialog, [&] {
        if (!analyzer) return;
        const QByteArray chunk = proc.readAllStandardOutput();
        if (!chunk.isEmpty()) {
            analyzer->feed_bytes(reinterpret_cast<const std::uint8_t*>(chunk.constData()),
                                 static_cast<std::size_t>(chunk.size()));
            const std::int64_t done = analyzer->processed_frames();
            if (est_total_frames > 0) {
                progress->setRange(0, 1000);
                progress->setValue(static_cast<int>(std::clamp<qint64>((done * 1000) / est_total_frames, 0, 995)));
                status_lbl->setText(QStringLiteral("Analyse vidéo haute vitesse · %1 / %2 images (%3 plans détectés)")
                    .arg(done).arg(est_total_frames).arg(static_cast<qulonglong>(analyzer->cut_frame_offsets().size())));
            } else {
                progress->setRange(0, 0);
                status_lbl->setText(QStringLiteral("Analyse vidéo haute vitesse · %1 images (%2 plans détectés)")
                    .arg(done).arg(static_cast<qulonglong>(analyzer->cut_frame_offsets().size())));
            }
        }
    });

    QObject::connect(&proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), &dialog,
        [&](int code, QProcess::ExitStatus exit_st) {
            run_btn->setEnabled(true);
            sens_combo->setEnabled(true);
            replace_check->setEnabled(true);
            cancel_btn->setText(QStringLiteral("Fermer"));
            if (cancelled) {
                progress->hide();
                status_lbl->setText(QStringLiteral("Analyse annulée."));
                return;
            }
            if (analyzer) {
                const QByteArray tail = proc.readAllStandardOutput();
                if (!tail.isEmpty()) {
                    analyzer->feed_bytes(reinterpret_cast<const std::uint8_t*>(tail.constData()),
                                         static_cast<std::size_t>(tail.size()));
                }
                analyzer->finish();
            }
            if (exit_st != QProcess::NormalExit || code != 0 || !analyzer) {
                progress->hide();
                const QString err = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed();
                QMessageBox::warning(&dialog, QStringLiteral("Analyse interrompue"),
                    err.isEmpty() ? QStringLiteral("FFmpeg n’a pas pu décoder le flux vidéo.") : err.right(600));
                return;
            }

            const auto cuts = analyzer->cut_timecodes();
            const std::size_t added = document_->add_shot_markers_batch(cuts, replace_check->isChecked());
            setDirty(true);
            refreshTimeline();
            progress->setRange(0, 1000);
            progress->setValue(1000);
            status_label_->setText(
                QStringLiteral("%1 changement(s) de plan détecté(s) et placés sur la bande.")
                    .arg(static_cast<qulonglong>(cuts.size())));
            Q_UNUSED(added);
            dialog.accept();
        });

    QObject::connect(run_btn, &QPushButton::clicked, &dialog, [&] {
        cancelled = false;
        const auto sens = static_cast<ShotSensitivity>(sens_combo->currentData().toInt());
        analyzer = std::make_unique<ShotCutAnalyzer>(doc_fps, sens, video_start_);
        run_btn->setEnabled(false);
        sens_combo->setEnabled(false);
        replace_check->setEnabled(false);
        cancel_btn->setText(QStringLiteral("Annuler"));
        progress->setRange(0, est_total_frames > 0 ? 1000 : 0);
        progress->setValue(0);
        progress->show();
        status_lbl->setText(QStringLiteral("Démarrage du décodage miniature 160×90…"));

        proc.setProcessChannelMode(QProcess::SeparateChannels);
        proc.start(ffmpeg, {
            QStringLiteral("-nostdin"),
            QStringLiteral("-hide_banner"),
            QStringLiteral("-loglevel"), QStringLiteral("error"),
            QStringLiteral("-hwaccel"), QStringLiteral("auto"),
            QStringLiteral("-i"), video_path_,
            QStringLiteral("-an"), QStringLiteral("-sn"), QStringLiteral("-dn"),
            QStringLiteral("-vf"), QStringLiteral("fps=%1,scale=160:90:flags=fast_bilinear,format=gray").arg(doc_fps),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-")
        });
    });

    QObject::connect(cancel_btn, &QPushButton::clicked, &dialog, [&] {
        if (proc.state() != QProcess::NotRunning) {
            cancelled = true;
            proc.kill();
        } else {
            dialog.reject();
        }
    });

    QObject::connect(&dialog, &QDialog::finished, &proc, [&] {
        if (proc.state() != QProcess::NotRunning) {
            cancelled = true;
            proc.kill();
            proc.waitForFinished(1000);
        }
    });

    dialog.exec();
}

void MainWindow::openAutoSyncStudio() {
    if (timeline_ && timeline_->isEditingText()) timeline_->commitOrCancelEdit(true);

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Auto-Sync IA & Plans | Rythmo"));
    dialog.setMinimumSize(680, 600);
    dialog.resize(740, 650);
    dialog.setStyleSheet(styleSheet());

    QSettings settings(QStringLiteral("Dubia Productions"), QStringLiteral("Rythmo by Dubia Productions"));

    auto* root = new QVBoxLayout(&dialog);
    root->setContentsMargins(26, 22, 26, 20);
    root->setSpacing(12);

    auto* heading = new QLabel(QStringLiteral("Auto-Sync IA · Transcription, Anglais & Plans"), &dialog);
    heading->setStyleSheet(QStringLiteral("font-size: 15.5pt; font-weight: 700; color: #F4F4F6;"));
    auto* subtitle = new QLabel(
        QStringLiteral("Transcrit la voix au mot près, génère les répliques en anglais parfaitement calées sur l’attaque vocale et détecte les changements de plan — 100 % en local."),
        &dialog);
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet(QStringLiteral("color: #8A8A93; font-size: 9.5pt;"));

    // 1. Video Source Card
    auto* source_card = new QFrame(&dialog);
    source_card->setObjectName(QStringLiteral("studioCard"));
    auto* src_layout = new QHBoxLayout(source_card);
    src_layout->setContentsMargins(14, 11, 14, 11);
    src_layout->setSpacing(10);
    auto* src_lbl = new QLabel(QStringLiteral("Vidéo source"), source_card);
    src_lbl->setStyleSheet(QStringLiteral("color: #C4C4CC; font-weight: 600;"));
    auto* src_edit = new QLineEdit(video_path_, source_card);
    src_edit->setPlaceholderText(QStringLiteral("Sélectionnez une vidéo (.mp4, .mov, .mkv…)"));
    auto* src_browse = new QPushButton(QStringLiteral("Parcourir…"), source_card);
    src_layout->addWidget(src_lbl);
    src_layout->addWidget(src_edit, 1);
    src_layout->addWidget(src_browse);

    QObject::connect(src_browse, &QPushButton::clicked, &dialog, [&dialog, src_edit] {
        const QString picked = QFileDialog::getOpenFileName(
            &dialog,
            QStringLiteral("Choisir la vidéo à synchroniser"),
            src_edit->text().isEmpty() ? QString{} : QFileInfo(src_edit->text()).absolutePath(),
            QStringLiteral("Vidéos (*.mp4 *.m4v *.mov *.mkv *.avi *.webm *.wmv *.mpg *.mpeg *.ts *.mts *.m2ts *.mxf);;Tous les fichiers (*.*)"));
        if (!picked.isEmpty()) src_edit->setText(picked);
    });

    // 2. AI Speech & Sync Card
    auto* ai_card = new QFrame(&dialog);
    ai_card->setObjectName(QStringLiteral("studioCard"));
    auto* ai_grid = new QGridLayout(ai_card);
    ai_grid->setContentsMargins(16, 14, 16, 14);
    ai_grid->setHorizontalSpacing(12);
    ai_grid->setVerticalSpacing(9);

    auto* enable_asr = new QCheckBox(QStringLiteral("Transcrire et synchroniser automatiquement les répliques"), ai_card);
    enable_asr->setChecked(true);
    enable_asr->setStyleSheet(QStringLiteral("font-weight: 700; color: #F4F4F6;"));

    auto* mode_lbl = new QLabel(QStringLiteral("Langue des répliques"), ai_card);
    mode_lbl->setStyleSheet(QStringLiteral("color: #A8A8B2;"));
    auto* mode_combo = new QComboBox(ai_card);
    mode_combo->addItem(QStringLiteral("Mettre en anglais synchronisé (Traduction auto ou EN natif)"), QStringLiteral("english"));
    mode_combo->addItem(QStringLiteral("Conserver la langue parlée d’origine"), QStringLiteral("original"));
    const QString saved_mode = settings.value(QStringLiteral("autosync/mode"), QStringLiteral("english")).toString();
    mode_combo->setCurrentIndex(std::max(0, mode_combo->findData(saved_mode)));

    auto* src_lang_lbl = new QLabel(QStringLiteral("Langue parlée vidéo"), ai_card);
    src_lang_lbl->setStyleSheet(QStringLiteral("color: #A8A8B2;"));
    auto* src_lang_combo = new QComboBox(ai_card);
    src_lang_combo->addItem(QStringLiteral("Détection automatique"), QStringLiteral("auto"));
    src_lang_combo->addItem(QStringLiteral("Anglais (EN)"), QStringLiteral("en"));
    src_lang_combo->addItem(QStringLiteral("Français (FR)"), QStringLiteral("fr"));
    src_lang_combo->addItem(QStringLiteral("Japonais (JA)"), QStringLiteral("ja"));
    src_lang_combo->addItem(QStringLiteral("Espagnol (ES)"), QStringLiteral("es"));
    src_lang_combo->addItem(QStringLiteral("Allemand (DE)"), QStringLiteral("de"));
    src_lang_combo->addItem(QStringLiteral("Italien (IT)"), QStringLiteral("it"));
    src_lang_combo->addItem(QStringLiteral("Portugais (PT)"), QStringLiteral("pt"));
    src_lang_combo->addItem(QStringLiteral("Coréen (KO)"), QStringLiteral("ko"));
    src_lang_combo->addItem(QStringLiteral("Chinois (ZH)"), QStringLiteral("zh"));
    src_lang_combo->addItem(QStringLiteral("Russe (RU)"), QStringLiteral("ru"));

    auto* profile_lbl = new QLabel(QStringLiteral("Précision IA"), ai_card);
    profile_lbl->setStyleSheet(QStringLiteral("color: #A8A8B2;"));
    auto* profile_combo = new QComboBox(ai_card);
    profile_combo->addItem(
        QStringLiteral("Précision Doublage (Large-v3-Turbo 128-mel + VAD 10ms · Recommandé)"),
        QStringLiteral("turbo-precise"));
    profile_combo->addItem(
        QStringLiteral("Équilibré (Medium Deux-Passes + VAD 10ms · ~1,5 Go)"),
        QStringLiteral("medium"));
    profile_combo->addItem(
        QStringLiteral("Ultra-Pointilleux Max (Large-v3 Complet + VAD 10ms · ~3,0 Go)"),
        QStringLiteral("large-v3"));
    profile_combo->addItem(
        QStringLiteral("Léger & Rapide (Small + VAD 10ms · ~480 Mo)"),
        QStringLiteral("small"));
    const QString saved_prof = settings.value(QStringLiteral("autosync/profile_v2"), QStringLiteral("turbo-precise")).toString();
    profile_combo->setCurrentIndex(std::max(0, profile_combo->findData(saved_prof)));

    auto* track_lbl = new QLabel(QStringLiteral("Piste & personnage"), ai_card);
    track_lbl->setStyleSheet(QStringLiteral("color: #A8A8B2;"));
    auto* dest_row = new QHBoxLayout;
    dest_row->setSpacing(8);
    auto* track_combo = new QComboBox(ai_card);
    for (int t = 0; t < 4; ++t) {
        track_combo->addItem(QStringLiteral("Piste %1").arg(t + 1), t);
    }
    track_combo->setCurrentIndex(0);

    auto* role_combo = new QComboBox(ai_card);
    if (document_) {
        for (const auto& r : document_->roles()) {
            role_combo->addItem(as_qstr(r.name), as_qstr(r.id));
        }
    }
    role_combo->addItem(QStringLiteral("Créer « Voix EN » / « Voix »"), QStringLiteral("__new__"));
    dest_row->addWidget(track_combo);
    dest_row->addWidget(role_combo, 1);

    auto* replace_lines_check = new QCheckBox(QStringLiteral("Remplacer les répliques existantes sur la piste choisie"), ai_card);
    replace_lines_check->setChecked(true);

    ai_grid->addWidget(enable_asr, 0, 0, 1, 2);
    ai_grid->addWidget(mode_lbl, 1, 0);
    ai_grid->addWidget(mode_combo, 1, 1);
    ai_grid->addWidget(src_lang_lbl, 2, 0);
    ai_grid->addWidget(src_lang_combo, 2, 1);
    ai_grid->addWidget(profile_lbl, 3, 0);
    ai_grid->addWidget(profile_combo, 3, 1);
    ai_grid->addWidget(track_lbl, 4, 0);
    ai_grid->addLayout(dest_row, 4, 1);
    ai_grid->addWidget(replace_lines_check, 5, 0, 1, 2);
    ai_grid->setColumnStretch(1, 1);

    QObject::connect(enable_asr, &QCheckBox::toggled, &dialog, [=](bool on) {
        mode_combo->setEnabled(on);
        src_lang_combo->setEnabled(on);
        profile_combo->setEnabled(on);
        track_combo->setEnabled(on);
        role_combo->setEnabled(on);
        replace_lines_check->setEnabled(on);
    });

    // 3. Shot Detection Card
    auto* shot_card = new QFrame(&dialog);
    shot_card->setObjectName(QStringLiteral("studioCard"));
    auto* shot_grid = new QGridLayout(shot_card);
    shot_grid->setContentsMargins(16, 12, 16, 12);
    shot_grid->setHorizontalSpacing(12);
    shot_grid->setVerticalSpacing(8);

    auto* enable_shots = new QCheckBox(QStringLiteral("Détecter intelligemment les changements de plan"), shot_card);
    enable_shots->setChecked(true);
    enable_shots->setStyleSheet(QStringLiteral("font-weight: 700; color: #F4F4F6;"));

    auto* shot_sens_lbl = new QLabel(QStringLiteral("Sensibilité plans"), shot_card);
    shot_sens_lbl->setStyleSheet(QStringLiteral("color: #A8A8B2;"));
    auto* shot_sens_combo = new QComboBox(shot_card);
    shot_sens_combo->addItem(QStringLiteral("Studio (Équilibrée - Recommandé)"), static_cast<int>(ShotSensitivity::Studio));
    shot_sens_combo->addItem(QStringLiteral("Douce (Coupes franches)"), static_cast<int>(ShotSensitivity::Conservative));
    shot_sens_combo->addItem(QStringLiteral("Sensible (Scènes sombres / subtiles)"), static_cast<int>(ShotSensitivity::High));

    auto* replace_shots_check = new QCheckBox(QStringLiteral("Remplacer les changements de plan existants"), shot_card);
    replace_shots_check->setChecked(true);

    shot_grid->addWidget(enable_shots, 0, 0, 1, 2);
    shot_grid->addWidget(shot_sens_lbl, 1, 0);
    shot_grid->addWidget(shot_sens_combo, 1, 1);
    shot_grid->addWidget(replace_shots_check, 2, 0, 1, 2);
    shot_grid->setColumnStretch(1, 1);

    QObject::connect(enable_shots, &QCheckBox::toggled, &dialog, [=](bool on) {
        shot_sens_combo->setEnabled(on);
        replace_shots_check->setEnabled(on);
    });

    // 4. Status + Progress + Actions
    auto* status_box = new QLabel(QStringLiteral("Traitement 100 % local · Les modèles sont mis en cache sur cet appareil."), &dialog);
    status_box->setWordWrap(true);
    status_box->setStyleSheet(QStringLiteral(
        "background: #161619; border: 1px solid #25252B; border-radius: 6px; padding: 9px 12px; color: #9A9AA4; font-size: 9pt;"));

    auto* progress_bar = new QProgressBar(&dialog);
    progress_bar->setRange(0, 1000);
    progress_bar->hide();

    auto* btn_row = new QHBoxLayout;
    auto* import_srt_btn = new QPushButton(QStringLiteral("Importer un SRT…"), &dialog);
    import_srt_btn->setObjectName(QStringLiteral("ghostButton"));
    auto* cancel_btn = new QPushButton(QStringLiteral("Fermer"), &dialog);
    auto* start_btn = new QPushButton(QStringLiteral("Lancer l’Auto-Sync"), &dialog);
    start_btn->setObjectName(QStringLiteral("primaryButton"));
    start_btn->setMinimumHeight(34);
    btn_row->addWidget(import_srt_btn);
    btn_row->addStretch(1);
    btn_row->addWidget(cancel_btn);
    btn_row->addWidget(start_btn);

    root->addWidget(heading);
    root->addWidget(subtitle);
    root->addWidget(source_card);
    root->addWidget(ai_card);
    root->addWidget(shot_card);
    root->addStretch(1);
    root->addWidget(status_box);
    root->addWidget(progress_bar);
    root->addLayout(btn_row);

    QObject::connect(import_srt_btn, &QPushButton::clicked, &dialog, [this, &dialog] {
        dialog.reject();
        importSrtSubtitles();
    });

    // Async state machine for Shot Detection + Python Whisper Auto-Sync
    const QString app_data_dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const QString shared_runtime_root = QDir(app_data_dir).filePath(QStringLiteral("cinematic_separation_runtime"));
    const QString autosync_root = QDir(app_data_dir).filePath(QStringLiteral("autosync_runtime"));
    const QString whisper_models_dir = QDir(autosync_root).filePath(QStringLiteral("models"));
    QDir().mkpath(whisper_models_dir);

    bool arm64_runtime = false;
#if defined(Q_OS_WIN) && (defined(_M_ARM64) || defined(__aarch64__))
    arm64_runtime = true;
#elif defined(Q_OS_MACOS)
    {
        QProcess arm_probe;
        arm_probe.start(QStringLiteral("/usr/sbin/sysctl"), {QStringLiteral("-n"), QStringLiteral("hw.optional.arm64")});
        if (arm_probe.waitForFinished(1000) && arm_probe.exitCode() == 0)
            arm64_runtime = arm_probe.readAllStandardOutput().trimmed() == QByteArrayLiteral("1");
    }
#elif defined(Q_OS_LINUX)
    {
        const QString arch = QSysInfo::currentCpuArchitecture().toLower();
        arm64_runtime = arch == QStringLiteral("arm64") || arch == QStringLiteral("aarch64");
    }
#endif

    const QString base_python_dir = QDir(shared_runtime_root).filePath(arm64_runtime
        ? QStringLiteral("python-arm64") : QStringLiteral("python-x64"));
#ifdef Q_OS_WIN
    const QString base_python_exe = QDir(base_python_dir).filePath(QStringLiteral("python.exe"));
    const QString python_archive = QDir(shared_runtime_root).filePath(arm64_runtime
        ? QStringLiteral("python-3.12.10-embed-arm64.zip") : QStringLiteral("python-3.12.10-embed-amd64.zip"));
    const QString venv_python_exe = base_python_exe; // Windows embeddable python shares site-packages cleanly
#else
    const QString base_python_exe = QDir(base_python_dir).filePath(QStringLiteral("python/bin/python3"));
    const QString python_archive = QDir(shared_runtime_root).filePath(arm64_runtime
        ? QStringLiteral("python-runtime-arm64.tar.gz") : QStringLiteral("python-runtime-x64.tar.gz"));
    const QString venv_dir = QDir(autosync_root).filePath(arm64_runtime ? QStringLiteral("venv-arm64") : QStringLiteral("venv-x64"));
    const QString venv_python_exe = QDir(venv_dir).filePath(QStringLiteral("bin/python3"));
#endif
    const QString worker_script_path = QDir(autosync_root).filePath(QStringLiteral("auto_sync_worker.py"));
    const QString get_pip_script = QDir(autosync_root).filePath(QStringLiteral("get-pip.py"));
    const QString curl_path = findSyncTool(QStringLiteral("curl"));
    const QString tar_path = findSyncTool(QStringLiteral("tar"));

    enum Stage {
        StageIdle = 0,
        StageShots,
        StageDownloadPython,
        StageExtractPython,
        StageCreateVenv,
        StageCheckPip,
        StageDownloadPip,
        StageInstallPip,
        StageCheckAsrDeps,
        StageInstallFasterWhisper,
        StageInstallOpenAiWhisperFallback,
        StageExtractAudio,
        StageRunAsrWorker
    };

    QProcess proc(&dialog);
    QTemporaryDir temp_job_dir;
    std::unique_ptr<ShotCutAnalyzer> shot_analyzer;
    std::vector<Timecode> detected_shots;
    Stage stage = StageIdle;
    bool running = false;
    bool cancelled = false;
    QString job_video_path;
    QString job_ffmpeg;
    QString job_audio_wav;
    QString job_output_json;
    QString active_python_exe;
    QString stderr_tail;
    int job_fps = 25;
    Timecode job_video_start{};

    const auto set_controls_locked = [&](bool locked) {
        src_edit->setEnabled(!locked);
        src_browse->setEnabled(!locked);
        enable_asr->setEnabled(!locked);
        ai_card->setEnabled(!locked);
        shot_card->setEnabled(!locked);
        import_srt_btn->setEnabled(!locked);
        start_btn->setEnabled(!locked);
        cancel_btn->setText(locked ? QStringLiteral("Annuler") : QStringLiteral("Fermer"));
        running = locked;
    };

    const auto fail_pipeline = [&](const QString& msg) {
        stage = StageIdle;
        set_controls_locked(false);
        progress_bar->hide();
        status_box->setText(QStringLiteral("Échec : %1").arg(msg));
        if (!cancelled && dialog.isVisible()) {
            QMessageBox::warning(&dialog, QStringLiteral("Auto-Sync IA interrompu"), msg);
        }
    };

    const auto start_proc = [&](Stage next_stage, const QString& program, const QStringList& args,
                                const QString& label, bool separate_channels = false) {
        stage = next_stage;
        stderr_tail.clear();
        status_box->setText(label);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        const QString tmp = QDir(autosync_root).filePath(QStringLiteral("tmp"));
        QDir().mkpath(tmp);
        QDir().mkpath(QDir(autosync_root).filePath(QStringLiteral("pip-cache")));
        env.insert(QStringLiteral("TEMP"), tmp);
        env.insert(QStringLiteral("TMP"), tmp);
        env.insert(QStringLiteral("TMPDIR"), tmp);
        env.insert(QStringLiteral("PIP_CACHE_DIR"), QDir(autosync_root).filePath(QStringLiteral("pip-cache")));
        env.insert(QStringLiteral("HF_HOME"), whisper_models_dir);
        env.insert(QStringLiteral("HF_HUB_DISABLE_XET"), QStringLiteral("1"));
        env.insert(QStringLiteral("HF_HUB_DISABLE_TELEMETRY"), QStringLiteral("1"));
        env.insert(QStringLiteral("HF_HUB_DISABLE_PROGRESS_BARS"), QStringLiteral("1"));
        env.insert(QStringLiteral("HF_HUB_VERBOSITY"), QStringLiteral("error"));
        env.insert(QStringLiteral("CT2_VERBOSE"), QStringLiteral("-1"));
        env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
        env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
        if (!job_ffmpeg.isEmpty()) {
            const QString ff_dir = QFileInfo(job_ffmpeg).absolutePath();
            const QString old_path = env.value(QStringLiteral("PATH"));
            env.insert(QStringLiteral("PATH"), ff_dir + QDir::listSeparator() + old_path);
        }
        proc.setProcessEnvironment(env);
        proc.setProcessChannelMode(separate_channels ? QProcess::SeparateChannels : QProcess::MergedChannels);
        proc.start(program, args);
    };

    const auto finalize_all = [&](const QJsonArray* synced_cues, const QString& lang_summary) {
        if (!document_) {
            document_ = std::make_unique<DetxDocument>(DetxDocument::create(job_fps));
            document_path_.clear();
            video_start_ = job_video_start;
            resetUndoHistory(false);
        }
        showEditor();
        if (QDir::cleanPath(video_path_) != QDir::cleanPath(job_video_path)) {
            loadVideo(job_video_path, true);
        } else {
            document_->set_video_reference(as_utf8(job_video_path));
        }

        std::size_t added_lines = 0;
        if (synced_cues && enable_asr->isChecked()) {
            const QString default_role_name = (mode_combo->currentData().toString() == QStringLiteral("english"))
                ? QStringLiteral("Voix EN")
                : QStringLiteral("Voix");
            const std::string role_id = ensureOrCreateRole(
                *document_, role_combo->currentData().toString(), default_role_name);
            const int target_track = std::clamp(track_combo->currentData().toInt(), 0, 3);
            const auto specs = jsonCuesToSyncLines(*synced_cues, role_id, target_track, document_->fps(), video_start_);
            added_lines = document_->add_lines_batch(specs, replace_lines_check->isChecked(), target_track);
            selected_timeline_track_ = target_track;
            updateTrackPills();
        }

        if (enable_shots->isChecked()) {
            document_->add_shot_markers_batch(detected_shots, replace_shots_check->isChecked());
        }

        if (lines_search_edit_) lines_search_edit_->clear();
        setDirty(true);
        refreshTable();
        refreshTimeline();

        QStringList report;
        if (enable_asr->isChecked()) {
            report << QStringLiteral("%1 réplique(s) synchronisée(s)%2")
                          .arg(static_cast<qulonglong>(added_lines))
                          .arg(lang_summary.isEmpty() ? QString{} : QStringLiteral(" (%1)").arg(lang_summary));
        }
        if (enable_shots->isChecked()) {
            report << QStringLiteral("%1 changement(s) de plan")
                          .arg(static_cast<qulonglong>(detected_shots.size()));
        }
        status_label_->setText(QStringLiteral("Auto-Sync terminé · ") + report.join(QStringLiteral(" · ")));
        set_controls_locked(false);
        dialog.accept();
    };

    std::function<void()> begin_asr_phase;
    begin_asr_phase = [&] {
        // Materialize embedded auto_sync_worker.py
        QFile worker_res(QStringLiteral(":/runtime/auto_sync_worker.py"));
        if (!worker_res.open(QIODevice::ReadOnly)) {
            fail_pipeline(QStringLiteral("Le script interne auto_sync_worker.py est introuvable dans les ressources."));
            return;
        }
        QDir().mkpath(autosync_root);
        QSaveFile out_worker(worker_script_path);
        out_worker.setDirectWriteFallback(true);
        const QByteArray worker_bytes = worker_res.readAll();
        if (!out_worker.open(QIODevice::WriteOnly) ||
            out_worker.write(worker_bytes) != worker_bytes.size() ||
            !out_worker.commit()) {
            fail_pipeline(QStringLiteral("Impossible d’écrire le worker local Auto-Sync."));
            return;
        }

        progress_bar->setRange(0, 0);
        if (QFileInfo::exists(venv_python_exe)) {
            active_python_exe = venv_python_exe;
            start_proc(StageCheckAsrDeps, active_python_exe,
                {QStringLiteral("-c"), QStringLiteral("import numpy; import faster_whisper; print('OK')")},
                QStringLiteral("Vérification du moteur IA Whisper local…"));
            return;
        }

#ifdef Q_OS_WIN
        if (!QFileInfo::exists(base_python_exe)) {
            if (curl_path.isEmpty()) {
                fail_pipeline(QStringLiteral("curl.exe est requis pour télécharger le runtime Python 3.12 isolé."));
                return;
            }
            QDir().mkpath(shared_runtime_root);
            start_proc(StageDownloadPython, curl_path,
                {QStringLiteral("--location"), QStringLiteral("--proto"), QStringLiteral("=https"),
                 QStringLiteral("--fail"), QStringLiteral("--retry"), QStringLiteral("3"),
                 QStringLiteral("--output"), python_archive,
                 QStringLiteral("https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-")
                     + (arm64_runtime ? QStringLiteral("arm64") : QStringLiteral("amd64")) + QStringLiteral(".zip")},
                QStringLiteral("Téléchargement du runtime Python 3.12 isolé…"));
            return;
        }
        active_python_exe = base_python_exe;
        start_proc(StageCheckPip, active_python_exe,
            {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("--version")},
            QStringLiteral("Vérification du gestionnaire de paquets Python…"));
#else
        if (QFileInfo::exists(base_python_exe)) {
            start_proc(StageCreateVenv, base_python_exe,
                {QStringLiteral("-m"), QStringLiteral("venv"), venv_dir},
                QStringLiteral("Création de l’environnement IA isolé Auto-Sync…"));
            return;
        }
        QFile bundled_py(QStringLiteral(":/runtime/python-runtime.tar.gz"));
        if (bundled_py.open(QIODevice::ReadOnly) && !tar_path.isEmpty()) {
            QDir().mkpath(base_python_dir);
            QSaveFile arc(python_archive);
            arc.setDirectWriteFallback(true);
            const QByteArray bytes = bundled_py.readAll();
            if (arc.open(QIODevice::WriteOnly) && arc.write(bytes) == bytes.size() && arc.commit()) {
                start_proc(StageExtractPython, tar_path,
                    {QStringLiteral("-xzf"), python_archive, QStringLiteral("-C"), base_python_dir},
                    QStringLiteral("Extraction du runtime Python natif embarqué…"));
                return;
            }
        }
        // Fallback for lightweight local developer builds without embedded python-runtime.tar.gz
        const QString sys_py = findSyncTool(QStringLiteral("python3"));
        if (sys_py.isEmpty()) {
            fail_pipeline(QStringLiteral("Aucun runtime Python 3 natif n’a été trouvé."));
            return;
        }
        start_proc(StageCreateVenv, sys_py,
            {QStringLiteral("-m"), QStringLiteral("venv"), venv_dir},
            QStringLiteral("Préparation de l’environnement Python local…"));
#endif
    };

    QObject::connect(&proc, &QProcess::readyReadStandardOutput, &dialog, [&] {
        if (stage == StageShots && shot_analyzer) {
            const QByteArray chunk = proc.readAllStandardOutput();
            if (!chunk.isEmpty()) {
                shot_analyzer->feed_bytes(reinterpret_cast<const std::uint8_t*>(chunk.constData()),
                                          static_cast<std::size_t>(chunk.size()));
                status_box->setText(
                    QStringLiteral("Détection des plans · %1 images analysées (%2 plans trouvés)…")
                        .arg(shot_analyzer->processed_frames())
                        .arg(static_cast<qulonglong>(shot_analyzer->cut_frame_offsets().size())));
            }
            return;
        }
        const QString out = QString::fromUtf8(proc.readAllStandardOutput());
        const auto lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString& raw_line : lines) {
            const QString ln = raw_line.trimmed();
            if (ln.startsWith(QStringLiteral("RYTHMO_PROGRESS:"))) {
                const QString rest = ln.mid(16);
                const int colon = rest.indexOf(QLatin1Char(':'));
                if (colon > 0) {
                    const int permille = rest.left(colon).toInt();
                    const QString msg = rest.mid(colon + 1).trimmed();
                    progress_bar->setRange(0, 1000);
                    const int base_p = enable_shots->isChecked() ? 150 : 0;
                    const int scaled = base_p + ((1000 - base_p) * std::clamp(permille, 0, 1000)) / 1000;
                    progress_bar->setValue(scaled);
                    if (!msg.isEmpty()) status_box->setText(msg);
                }
            } else if (!ln.isEmpty()) {
                stderr_tail += ln + QLatin1Char('\n');
                if (stderr_tail.size() > 4000) stderr_tail.remove(0, stderr_tail.size() - 4000);
            }
        }
    });

    QObject::connect(&proc, &QProcess::readyReadStandardError, &dialog, [&] {
        const QString err = QString::fromUtf8(proc.readAllStandardError());
        if (!err.isEmpty()) {
            stderr_tail += err;
            if (stderr_tail.size() > 4000) stderr_tail.remove(0, stderr_tail.size() - 4000);
        }
    });

    QObject::connect(&proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), &dialog,
        [&](int code, QProcess::ExitStatus exit_st) {
            const Stage completed = stage;
            if (cancelled) {
                stage = StageIdle;
                set_controls_locked(false);
                progress_bar->hide();
                status_box->setText(QStringLiteral("Opération annulée."));
                return;
            }
            const bool ok = (exit_st == QProcess::NormalExit && code == 0);

            if (completed == StageShots) {
                if (shot_analyzer) {
                    const QByteArray rem = proc.readAllStandardOutput();
                    if (!rem.isEmpty()) {
                        shot_analyzer->feed_bytes(reinterpret_cast<const std::uint8_t*>(rem.constData()),
                                                  static_cast<std::size_t>(rem.size()));
                    }
                    shot_analyzer->finish();
                    detected_shots = shot_analyzer->cut_timecodes();
                }
                if (!ok) {
                    fail_pipeline(QStringLiteral("L’analyse vidéo des plans a échoué : %1").arg(stderr_tail.trimmed().right(400)));
                    return;
                }
                if (!enable_asr->isChecked()) {
                    finalize_all(nullptr, {});
                    return;
                }
                progress_bar->setRange(0, 1000);
                progress_bar->setValue(150);
                begin_asr_phase();
                return;
            }

            if (completed == StageDownloadPython) {
                if (!ok || tar_path.isEmpty()) {
                    fail_pipeline(QStringLiteral("Impossible de télécharger le runtime Python 3.12."));
                    return;
                }
                QDir().mkpath(base_python_dir);
                start_proc(StageExtractPython, tar_path,
                    {QStringLiteral("-xf"), python_archive, QStringLiteral("-C"), base_python_dir},
                    QStringLiteral("Extraction du runtime Python 3.12…"));
                return;
            }

            if (completed == StageExtractPython) {
                QFile::remove(python_archive);
                if (!ok) {
                    fail_pipeline(QStringLiteral("Échec de l’extraction du runtime Python."));
                    return;
                }
#ifdef Q_OS_WIN
                const QString pth_path = QDir(base_python_dir).filePath(QStringLiteral("python312._pth"));
                QFile pth(pth_path);
                if (pth.open(QIODevice::ReadOnly | QIODevice::Text)) {
                    QString content = QString::fromUtf8(pth.readAll());
                    pth.close();
                    if (!content.contains(QStringLiteral("Lib\\site-packages")))
                        content.replace(QStringLiteral("python312.zip"), QStringLiteral("python312.zip\nLib\\site-packages"));
                    content.replace(QStringLiteral("#import site"), QStringLiteral("import site"));
                    if (pth.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                        pth.write(content.toUtf8());
                        pth.close();
                    }
                }
                QDir().mkpath(QDir(base_python_dir).filePath(QStringLiteral("Lib/site-packages")));
                active_python_exe = base_python_exe;
                start_proc(StageCheckPip, active_python_exe,
                    {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("--version")},
                    QStringLiteral("Vérification de pip…"));
#else
                start_proc(StageCreateVenv, base_python_exe,
                    {QStringLiteral("-m"), QStringLiteral("venv"), venv_dir},
                    QStringLiteral("Initialisation de l’environnement isolé Auto-Sync…"));
#endif
                return;
            }

            if (completed == StageCreateVenv) {
#ifndef Q_OS_WIN
                if (!ok || !QFileInfo::exists(venv_python_exe)) {
                    fail_pipeline(QStringLiteral("Impossible de créer l’environnement Python isolé : %1").arg(stderr_tail.trimmed().right(400)));
                    return;
                }
                active_python_exe = venv_python_exe;
                start_proc(StageCheckPip, active_python_exe,
                    {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("--version")},
                    QStringLiteral("Vérification de pip…"));
#endif
                return;
            }

            if (completed == StageCheckPip) {
                if (!ok) {
                    if (curl_path.isEmpty()) {
                        fail_pipeline(QStringLiteral("pip est absent et curl est introuvable pour l’initialiser."));
                        return;
                    }
                    start_proc(StageDownloadPip, curl_path,
                        {QStringLiteral("--location"), QStringLiteral("--proto"), QStringLiteral("=https"),
                         QStringLiteral("--fail"), QStringLiteral("--retry"), QStringLiteral("3"),
                         QStringLiteral("--output"), get_pip_script,
                         QStringLiteral("https://bootstrap.pypa.io/get-pip.py")},
                        QStringLiteral("Téléchargement sécurisé de pip…"));
                    return;
                }
                start_proc(StageCheckAsrDeps, active_python_exe,
                    {QStringLiteral("-c"), QStringLiteral("import numpy; import faster_whisper; print('OK')")},
                    QStringLiteral("Vérification du moteur IA Whisper…"));
                return;
            }

            if (completed == StageDownloadPip) {
                if (!ok) {
                    fail_pipeline(QStringLiteral("Téléchargement de get-pip.py impossible. Vérifiez votre connexion Internet."));
                    return;
                }
                start_proc(StageInstallPip, active_python_exe,
                    {get_pip_script, QStringLiteral("--disable-pip-version-check")},
                    QStringLiteral("Installation de pip…"));
                return;
            }

            if (completed == StageInstallPip) {
                if (!ok) {
                    fail_pipeline(QStringLiteral("Installation de pip impossible : %1").arg(stderr_tail.trimmed().right(400)));
                    return;
                }
                start_proc(StageInstallFasterWhisper, active_python_exe,
                    {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("install"),
                     QStringLiteral("--disable-pip-version-check"), QStringLiteral("--no-warn-script-location"),
                     QStringLiteral("numpy"), QStringLiteral("faster-whisper"), QStringLiteral("onnxruntime")},
                    QStringLiteral("Installation unique du moteur rapide Faster-Whisper (~55 Mo)…"));
                return;
            }

            if (completed == StageCheckAsrDeps) {
                if (!ok) {
                    // Check if fallback openai-whisper is already installed before installing faster-whisper
                    QProcess quick_check;
                    quick_check.start(active_python_exe, {QStringLiteral("-c"), QStringLiteral("import numpy, whisper")});
                    if (!quick_check.waitForFinished(4000) || quick_check.exitCode() != 0) {
                        start_proc(StageInstallFasterWhisper, active_python_exe,
                            {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("install"),
                             QStringLiteral("--disable-pip-version-check"), QStringLiteral("--no-warn-script-location"),
                             QStringLiteral("numpy"), QStringLiteral("faster-whisper"), QStringLiteral("onnxruntime")},
                            QStringLiteral("Installation unique du moteur rapide Faster-Whisper (~55 Mo)…"));
                        return;
                    }
                }
                job_audio_wav = QDir(temp_job_dir.path()).filePath(QStringLiteral("speech_16k.wav"));
                job_output_json = QDir(temp_job_dir.path()).filePath(QStringLiteral("autosync_result.json"));
                start_proc(StageExtractAudio, job_ffmpeg,
                    {QStringLiteral("-nostdin"), QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), job_video_path,
                     QStringLiteral("-vn"), QStringLiteral("-ac"), QStringLiteral("1"),
                     QStringLiteral("-ar"), QStringLiteral("16000"),
                     QStringLiteral("-af"), QStringLiteral("highpass=f=70,lowpass=f=7600"),
                     QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
                     job_audio_wav},
                    QStringLiteral("Extraction et filtrage vocal 16 kHz…"), true);
                return;
            }

            if (completed == StageInstallFasterWhisper) {
                if (!ok) {
                    // Automatic fallback for platforms without prebuilt CTranslate2 wheel (e.g. Windows ARM64)
                    start_proc(StageInstallOpenAiWhisperFallback, active_python_exe,
                        {QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("install"),
                         QStringLiteral("--disable-pip-version-check"), QStringLiteral("--no-warn-script-location"),
                         QStringLiteral("numpy"), QStringLiteral("torch"), QStringLiteral("openai-whisper")},
                        QStringLiteral("Installation du moteur compatible PyTorch Whisper…"));
                    return;
                }
                job_audio_wav = QDir(temp_job_dir.path()).filePath(QStringLiteral("speech_16k.wav"));
                job_output_json = QDir(temp_job_dir.path()).filePath(QStringLiteral("autosync_result.json"));
                start_proc(StageExtractAudio, job_ffmpeg,
                    {QStringLiteral("-nostdin"), QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), job_video_path,
                     QStringLiteral("-vn"), QStringLiteral("-ac"), QStringLiteral("1"),
                     QStringLiteral("-ar"), QStringLiteral("16000"),
                     QStringLiteral("-af"), QStringLiteral("highpass=f=70,lowpass=f=7600"),
                     QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
                     job_audio_wav},
                    QStringLiteral("Extraction et filtrage vocal 16 kHz…"), true);
                return;
            }

            if (completed == StageInstallOpenAiWhisperFallback) {
                if (!ok) {
                    fail_pipeline(QStringLiteral("Impossible d’installer le moteur Whisper local. Vérifiez votre connexion Internet.\n\n%1")
                        .arg(stderr_tail.trimmed().right(500)));
                    return;
                }
                job_audio_wav = QDir(temp_job_dir.path()).filePath(QStringLiteral("speech_16k.wav"));
                job_output_json = QDir(temp_job_dir.path()).filePath(QStringLiteral("autosync_result.json"));
                start_proc(StageExtractAudio, job_ffmpeg,
                    {QStringLiteral("-nostdin"), QStringLiteral("-y"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-i"), job_video_path,
                     QStringLiteral("-vn"), QStringLiteral("-ac"), QStringLiteral("1"),
                     QStringLiteral("-ar"), QStringLiteral("16000"),
                     QStringLiteral("-af"), QStringLiteral("highpass=f=70,lowpass=f=7600"),
                     QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
                     job_audio_wav},
                    QStringLiteral("Extraction et filtrage vocal 16 kHz…"), true);
                return;
            }

            if (completed == StageExtractAudio) {
                if (!ok || QFileInfo(job_audio_wav).size() < 256) {
                    fail_pipeline(QStringLiteral("La vidéo choisie ne contient pas de piste audio exploitable.\n%1")
                        .arg(stderr_tail.trimmed().right(400)));
                    return;
                }
                progress_bar->setRange(0, 1000);
                progress_bar->setValue(enable_shots->isChecked() ? 175 : 35);
                start_proc(StageRunAsrWorker, active_python_exe,
                    {worker_script_path,
                     QStringLiteral("--audio"), job_audio_wav,
                     QStringLiteral("--output"), job_output_json,
                     QStringLiteral("--model-dir"), whisper_models_dir,
                     QStringLiteral("--profile"), profile_combo->currentData().toString(),
                     QStringLiteral("--mode"), mode_combo->currentData().toString(),
                     QStringLiteral("--source-lang"), src_lang_combo->currentData().toString()},
                    QStringLiteral("Démarrage de la transcription et synchronisation IA…"), true);
                return;
            }

            if (completed == StageRunAsrWorker) {
                if (!ok) {
                    fail_pipeline(QStringLiteral("Le moteur de transcription IA a rencontré une erreur :\n%1")
                        .arg(stderr_tail.trimmed().right(600)));
                    return;
                }
                QFile res_file(job_output_json);
                if (!res_file.open(QIODevice::ReadOnly)) {
                    fail_pipeline(QStringLiteral("Le fichier de résultats IA est introuvable."));
                    return;
                }
                const QJsonObject res_obj = QJsonDocument::fromJson(res_file.readAll()).object();
                res_file.close();
                const QJsonArray cues_arr = res_obj.value(QStringLiteral("cues")).toArray();
                const QString s_lang = res_obj.value(QStringLiteral("source_language")).toString().toUpper();
                const QString o_lang = res_obj.value(QStringLiteral("output_language")).toString().toUpper();
                const QString summary_lang = (s_lang != o_lang && !s_lang.isEmpty() && !o_lang.isEmpty())
                    ? QStringLiteral("%1 -> %2").arg(s_lang, o_lang)
                    : o_lang;
                finalize_all(&cues_arr, summary_lang);
            }
        });

    QObject::connect(start_btn, &QPushButton::clicked, &dialog, [&] {
        if (!enable_asr->isChecked() && !enable_shots->isChecked()) {
            QMessageBox::information(&dialog, QStringLiteral("Aucune tâche sélectionnée"),
                QStringLiteral("Cochez au moins la transcription IA ou la détection des changements de plan."));
            return;
        }
        job_video_path = src_edit->text().trimmed();
        if (job_video_path.isEmpty() || !QFileInfo::exists(job_video_path)) {
            QMessageBox::warning(&dialog, QStringLiteral("Vidéo requise"),
                QStringLiteral("Choisissez un fichier vidéo valide avant de lancer l’Auto-Sync."));
            return;
        }
        job_ffmpeg = ffmpeg_path_.isEmpty() ? findSyncTool(QStringLiteral("ffmpeg")) : ffmpeg_path_;
        if (job_ffmpeg.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("FFmpeg introuvable"),
                QStringLiteral("FFmpeg doit être présent pour analyser l’audio et la vidéo."));
            return;
        }
        if (!temp_job_dir.isValid()) {
            QMessageBox::warning(&dialog, QStringLiteral("Dossier temporaire indisponible"),
                QStringLiteral("Impossible de créer un espace de travail temporaire."));
            return;
        }

        settings.setValue(QStringLiteral("autosync/mode"), mode_combo->currentData().toString());
        settings.setValue(QStringLiteral("autosync/profile_v2"), profile_combo->currentData().toString());

        cancelled = false;
        detected_shots.clear();
        job_fps = document_ ? document_->fps() : (timecode_fps_ > 0 ? timecode_fps_ : 25);
        job_video_start = document_ ? video_start_ : Timecode{0, 0, 0, 0};

        set_controls_locked(true);
        progress_bar->setRange(0, 0);
        progress_bar->show();

        if (enable_shots->isChecked()) {
            const auto sens = static_cast<ShotSensitivity>(shot_sens_combo->currentData().toInt());
            shot_analyzer = std::make_unique<ShotCutAnalyzer>(job_fps, sens, job_video_start);
            start_proc(StageShots, job_ffmpeg,
                {QStringLiteral("-nostdin"),
                 QStringLiteral("-hide_banner"),
                 QStringLiteral("-loglevel"), QStringLiteral("error"),
                 QStringLiteral("-hwaccel"), QStringLiteral("auto"),
                 QStringLiteral("-i"), job_video_path,
                 QStringLiteral("-an"), QStringLiteral("-sn"), QStringLiteral("-dn"),
                 QStringLiteral("-vf"), QStringLiteral("fps=%1,scale=160:90:flags=fast_bilinear,format=gray").arg(job_fps),
                 QStringLiteral("-f"), QStringLiteral("rawvideo"),
                 QStringLiteral("-")},
                QStringLiteral("Étape 1 · Détection haute vitesse des changements de plan…"), true);
        } else {
            begin_asr_phase();
        }
    });

    QObject::connect(cancel_btn, &QPushButton::clicked, &dialog, [&] {
        if (running && proc.state() != QProcess::NotRunning) {
            cancelled = true;
            proc.kill();
        } else {
            dialog.reject();
        }
    });

    QObject::connect(&dialog, &QDialog::finished, &proc, [&] {
        if (proc.state() != QProcess::NotRunning) {
            cancelled = true;
            proc.kill();
            proc.waitForFinished(1200);
        }
    });

    dialog.exec();
}

namespace {
constexpr auto kRythmoClipboardMime = "application/x-rythmo-cues+json";

std::string resolveRoleForPaste(DetxDocument& doc,
                                const QString& src_id,
                                const QString& src_name,
                                const QString& src_color) {
    const std::string id_u8 = as_utf8(src_id.trimmed());
    const std::string name_u8 = as_utf8(src_name.trimmed());
    for (const auto& r : doc.roles()) {
        if (!id_u8.empty() && r.id == id_u8 && (name_u8.empty() || r.name == name_u8)) {
            return r.id;
        }
    }
    if (!name_u8.empty()) {
        for (const auto& r : doc.roles()) {
            if (r.name == name_u8) return r.id;
        }
    }
    if (id_u8.empty() && name_u8.empty()) {
        if (!doc.roles().empty()) return doc.roles().front().id;
        return ensureOrCreateRole(doc, QStringLiteral("__new__"), QStringLiteral("Voix"));
    }
    std::string new_id = id_u8.empty() ? "role_1" : id_u8;
    for (int suffix = 1;
         std::any_of(doc.roles().begin(), doc.roles().end(), [&](const Role& r) { return r.id == new_id; });
         ++suffix) {
        new_id = (id_u8.empty() ? "role_" : (id_u8 + "_")) + std::to_string(suffix);
    }
    std::string color_u8 = as_utf8(src_color.trimmed());
    if (color_u8.size() != 7 || color_u8[0] != '#') color_u8 = "#60A5FA";
    const std::string final_name = name_u8.empty() ? new_id : name_u8;
    return doc.add_role(new_id, final_name, color_u8).id;
}
} // namespace

bool MainWindow::canPasteCues() const {
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) return false;
    if (mime->hasFormat(QLatin1String(kRythmoClipboardMime))) return true;
    return mime->hasText() && !mime->text().trimmed().isEmpty();
}

void MainWindow::copySelection(bool force_whole_line) {
    if (timeline_ && timeline_->isEditingText()) return;
    if (!document_ || document_->lines().empty()) return;

    std::vector<int> selected_rows;
    if (timeline_) {
        if (timeline_->selectedLine() >= 0) selected_rows.push_back(timeline_->selectedLine());
        for (int extra : timeline_->extraSelectedLines()) selected_rows.push_back(extra);
    }
    if (lines_table_ && lines_table_->selectionModel()) {
        for (const QModelIndex& idx : lines_table_->selectionModel()->selectedRows()) {
            selected_rows.push_back(idx.row());
        }
    }
    std::sort(selected_rows.begin(), selected_rows.end());
    selected_rows.erase(std::unique(selected_rows.begin(), selected_rows.end()), selected_rows.end());
    selected_rows.erase(
        std::remove_if(selected_rows.begin(), selected_rows.end(), [&](int r) {
            return r < 0 || r >= static_cast<int>(document_->lines().size());
        }),
        selected_rows.end());

    if (selected_rows.empty()) {
        status_label_->setText(QStringLiteral("Sélectionnez d’abord une réplique ou un morceau à copier."));
        return;
    }

    const int fps = document_->fps();
    const auto frame_to_ms = [fps](std::int64_t f) -> qint64 {
        return static_cast<qint64>(std::llround(static_cast<long double>(f) * 1000.0L / fps));
    };

    const bool copy_single_subsegment = !force_whole_line &&
        selected_rows.size() == 1 &&
        timeline_ &&
        timeline_->extraSelectedLines().empty() &&
        timeline_->selectedLine() == selected_rows.front() &&
        timeline_->selectedLineCueCount() > 1 &&
        timeline_->selectedCue() >= 0;

    auto lookup_role = [&](const std::string& role_id) -> std::pair<QString, QString> {
        for (const auto& r : document_->roles()) {
            if (r.id == role_id) return {as_qstr(r.name), as_qstr(r.color)};
        }
        return {as_qstr(role_id), QStringLiteral("#60A5FA")};
    };

    QJsonArray items;
    QStringList plain_texts;
    qint64 earliest_ms = std::numeric_limits<qint64>::max();
    int first_track = -1;
    bool multi_track = false;

    struct CollectedItem {
        qint64 start_ms{};
        int track{};
        QString role_id;
        QString role_name;
        QString role_color;
        QString full_text;
        QJsonArray rel_segments;
    };
    std::vector<CollectedItem> collected;

    if (copy_single_subsegment) {
        const auto& line = document_->lines()[static_cast<std::size_t>(selected_rows.front())];
        const auto [first_seg, seg_count] = timeline_->selectedCueSegmentRange();
        if (seg_count > 0 && first_seg < line.text_segments.size()) {
            const std::size_t end_seg = std::min(line.text_segments.size(), first_seg + seg_count);
            const Timecode fallback_in = line.lipsyncs.empty() ? Timecode{0, 0, 0, 0} : line.lipsyncs.front().timecode;
            const Timecode fallback_out = line.lipsyncs.empty() ? Timecode::from_frames(2, fps) : line.lipsyncs.back().timecode;
            const Timecode seg_in = line.text_segments[first_seg].start.value_or(fallback_in);
            const Timecode seg_out = line.text_segments[end_seg - 1].end.value_or(fallback_out);
            const qint64 in_ms = frame_to_ms(seg_in.to_frames(fps));
            const qint64 out_ms = std::max<qint64>(in_ms + 80, frame_to_ms(seg_out.to_frames(fps)));
            QString combined;
            for (std::size_t s = first_seg; s < end_seg; ++s) {
                combined += as_qstr(line.text_segments[s].text);
            }
            combined = combined.trimmed();
            const auto [r_name, r_color] = lookup_role(line.role_id);
            QJsonArray segs_json;
            QJsonObject so;
            so.insert(QStringLiteral("rel_start_ms"), 0);
            so.insert(QStringLiteral("rel_end_ms"), out_ms - in_ms);
            so.insert(QStringLiteral("text"), combined);
            segs_json.append(so);

            earliest_ms = in_ms;
            first_track = std::clamp(line.track, 0, 3);
            collected.push_back({in_ms, first_track, as_qstr(line.role_id), r_name, r_color, combined, segs_json});
        }
    } else {
        for (int row : selected_rows) {
            const auto& line = document_->lines()[static_cast<std::size_t>(row)];
            if (line.lipsyncs.empty()) continue;
            const qint64 in_ms = frame_to_ms(line.lipsyncs.front().timecode.to_frames(fps));
            const qint64 out_ms = std::max<qint64>(in_ms + 80, frame_to_ms(line.lipsyncs.back().timecode.to_frames(fps)));
            earliest_ms = std::min(earliest_ms, in_ms);
            const int tr = std::clamp(line.track, 0, 3);
            if (first_track < 0) first_track = tr;
            else if (first_track != tr) multi_track = true;

            QJsonArray segs_json;
            if (line.text_segments.size() >= 2) {
                for (const auto& seg : line.text_segments) {
                    if (!seg.start || !seg.end) continue;
                    const qint64 ss = std::max<qint64>(0, frame_to_ms(seg.start->to_frames(fps)) - in_ms);
                    const qint64 se = std::max<qint64>(ss + 40, frame_to_ms(seg.end->to_frames(fps)) - in_ms);
                    QJsonObject so;
                    so.insert(QStringLiteral("rel_start_ms"), ss);
                    so.insert(QStringLiteral("rel_end_ms"), se);
                    so.insert(QStringLiteral("text"), as_qstr(seg.text));
                    segs_json.append(so);
                }
            }
            if (segs_json.isEmpty()) {
                QJsonObject so;
                so.insert(QStringLiteral("rel_start_ms"), 0);
                so.insert(QStringLiteral("rel_end_ms"), out_ms - in_ms);
                so.insert(QStringLiteral("text"), as_qstr(line.text));
                segs_json.append(so);
            }
            const auto [r_name, r_color] = lookup_role(line.role_id);
            collected.push_back({in_ms, tr, as_qstr(line.role_id), r_name, r_color, as_qstr(line.text), segs_json});
        }
    }

    if (collected.empty()) return;
    std::stable_sort(collected.begin(), collected.end(), [](const CollectedItem& a, const CollectedItem& b) {
        return a.start_ms < b.start_ms;
    });
    earliest_ms = collected.front().start_ms;

    for (const auto& item : collected) {
        QJsonObject obj;
        obj.insert(QStringLiteral("offset_ms"), std::max<qint64>(0, item.start_ms - earliest_ms));
        obj.insert(QStringLiteral("track"), item.track);
        obj.insert(QStringLiteral("role_id"), item.role_id);
        obj.insert(QStringLiteral("role_name"), item.role_name);
        obj.insert(QStringLiteral("role_color"), item.role_color);
        obj.insert(QStringLiteral("segments"), item.rel_segments);
        items.append(obj);
        if (!item.full_text.trimmed().isEmpty()) plain_texts << item.full_text.trimmed();
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("version"), 1);
    payload.insert(QStringLiteral("source_fps"), fps);
    payload.insert(QStringLiteral("multi_track"), multi_track);
    payload.insert(QStringLiteral("items"), items);

    auto* mime = new QMimeData();
    mime->setData(QLatin1String(kRythmoClipboardMime), QJsonDocument(payload).toJson(QJsonDocument::Compact));
    mime->setText(plain_texts.join(QLatin1Char('\n')));
    QApplication::clipboard()->setMimeData(mime);

    if (copy_single_subsegment) {
        status_label_->setText(QStringLiteral("Morceau de réplique copié dans le presse-papiers."));
    } else if (collected.size() == 1) {
        status_label_->setText(QStringLiteral("Réplique copiée dans le presse-papiers."));
    } else {
        status_label_->setText(QStringLiteral("%1 répliques copiées dans le presse-papiers.")
            .arg(static_cast<qulonglong>(collected.size())));
    }
}

void MainWindow::removeLineSegment(int row, std::size_t first_segment, std::size_t segment_count) {
    if (!document_ || row < 0 || row >= static_cast<int>(document_->lines().size())) return;
    try {
        if (document_->remove_line_segment(static_cast<std::size_t>(row), first_segment, segment_count)) {
            setDirty(true);
            refreshTable();
            refreshTimeline();
            status_label_->setText(QStringLiteral("Morceau de réplique supprimé."));
        }
    } catch (const std::exception& error) {
        QMessageBox::warning(this, QStringLiteral("Suppression impossible"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::cutSelection(bool force_whole_line) {
    if (timeline_ && timeline_->isEditingText()) return;
    if (!document_ || document_->lines().empty()) return;

    std::vector<int> selected_rows;
    if (timeline_) {
        if (timeline_->selectedLine() >= 0) selected_rows.push_back(timeline_->selectedLine());
        for (int extra : timeline_->extraSelectedLines()) selected_rows.push_back(extra);
    }
    if (lines_table_ && lines_table_->selectionModel()) {
        for (const QModelIndex& idx : lines_table_->selectionModel()->selectedRows()) {
            selected_rows.push_back(idx.row());
        }
    }
    std::sort(selected_rows.begin(), selected_rows.end());
    selected_rows.erase(std::unique(selected_rows.begin(), selected_rows.end()), selected_rows.end());
    selected_rows.erase(
        std::remove_if(selected_rows.begin(), selected_rows.end(), [&](int r) {
            return r < 0 || r >= static_cast<int>(document_->lines().size());
        }),
        selected_rows.end());
    if (selected_rows.empty()) return;

    const bool cut_single_subsegment = !force_whole_line &&
        selected_rows.size() == 1 &&
        timeline_ &&
        timeline_->extraSelectedLines().empty() &&
        timeline_->selectedLine() == selected_rows.front() &&
        timeline_->selectedLineCueCount() > 1 &&
        timeline_->selectedCue() >= 0;

    copySelection(force_whole_line);

    try {
        if (cut_single_subsegment) {
            const auto [first_seg, seg_count] = timeline_->selectedCueSegmentRange();
            document_->remove_line_segment(static_cast<std::size_t>(selected_rows.front()), first_seg, seg_count);
            status_label_->setText(QStringLiteral("Morceau de réplique coupé."));
        } else {
            for (auto it = selected_rows.rbegin(); it != selected_rows.rend(); ++it) {
                if (*it >= 0 && *it < static_cast<int>(document_->lines().size())) {
                    document_->remove_line(document_->lines()[static_cast<std::size_t>(*it)]);
                }
            }
            status_label_->setText(selected_rows.size() == 1
                ? QStringLiteral("Réplique coupée.")
                : QStringLiteral("%1 répliques coupées.").arg(static_cast<qulonglong>(selected_rows.size())));
        }
        if (timeline_) timeline_->setExtraSelectedLines({});
        setDirty(true);
        refreshTable();
        refreshTimeline();
    } catch (const std::exception& error) {
        QMessageBox::warning(this, QStringLiteral("Action couper impossible"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::pasteClipboardAt(int target_track, qint64 target_position_ms) {
    if (timeline_ && timeline_->isEditingText()) return;
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) return;

    if (!document_) {
        document_ = std::make_unique<DetxDocument>(DetxDocument::create(timecode_fps_ > 0 ? timecode_fps_ : 25));
        document_path_.clear();
        video_start_ = {};
        resetUndoHistory(false);
        showEditor();
    }

    const int fps = document_->fps();
    const int clamped_track = std::clamp(target_track, 0, 3);
    const std::int64_t base_frames = video_start_.to_frames(fps);
    const auto ms_to_frames = [fps](qint64 ms) -> std::int64_t {
        return static_cast<std::int64_t>(std::llround(static_cast<long double>(std::max<qint64>(0, ms)) * fps / 1000.0L));
    };

    std::int64_t anchor_frame = std::max<std::int64_t>(0, base_frames + ms_to_frames(target_position_ms));

    std::vector<SyncLineSpec> specs;
    if (mime->hasFormat(QLatin1String(kRythmoClipboardMime))) {
        const QJsonObject payload = QJsonDocument::fromJson(mime->data(QLatin1String(kRythmoClipboardMime))).object();
        const bool multi_track = payload.value(QStringLiteral("multi_track")).toBool(false);
        const QJsonArray items = payload.value(QStringLiteral("items")).toArray();
        if (items.isEmpty()) return;

        // If pasting again at the exact same start frame on the same track, nudge right after the existing cue
        // so consecutive Cmd+V presses lay down cues cleanly one after another instead of stacking invisibly!
        if (!multi_track) {
            bool bumped = true;
            int guard = 0;
            while (bumped && guard++ < 64) {
                bumped = false;
                for (const auto& existing : document_->lines()) {
                    if (existing.track != clamped_track || existing.lipsyncs.empty()) continue;
                    const auto ex_in = existing.lipsyncs.front().timecode.to_frames(fps);
                    const auto ex_out = existing.lipsyncs.back().timecode.to_frames(fps);
                    if (ex_in == anchor_frame) {
                        anchor_frame = std::max(anchor_frame + 2, ex_out + 2);
                        bumped = true;
                        break;
                    }
                }
            }
        }

        specs.reserve(static_cast<std::size_t>(items.size()));
        for (const auto& val : items) {
            const QJsonObject obj = val.toObject();
            const qint64 offset_ms = std::max<qint64>(0, static_cast<qint64>(obj.value(QStringLiteral("offset_ms")).toDouble()));
            const int dest_track = multi_track
                ? std::clamp(obj.value(QStringLiteral("track")).toInt(clamped_track), 0, 3)
                : clamped_track;
            const std::string role_id = resolveRoleForPaste(
                *document_,
                obj.value(QStringLiteral("role_id")).toString(),
                obj.value(QStringLiteral("role_name")).toString(),
                obj.value(QStringLiteral("role_color")).toString());

            const std::int64_t line_start_f = anchor_frame + ms_to_frames(offset_ms);
            const QJsonArray rel_segs = obj.value(QStringLiteral("segments")).toArray();
            if (rel_segs.isEmpty()) continue;

            SyncLineSpec spec;
            spec.role_id = role_id;
            spec.track = dest_track;
            std::int64_t cursor = line_start_f;
            for (int si = 0; si < rel_segs.size(); ++si) {
                const QJsonObject so = rel_segs[si].toObject();
                const qint64 rel_e = std::max<qint64>(40, static_cast<qint64>(so.value(QStringLiteral("rel_end_ms")).toDouble()));
                const std::int64_t seg_end_f = std::max<std::int64_t>(cursor + 1, line_start_f + ms_to_frames(rel_e));
                spec.segments.push_back({
                    as_utf8(so.value(QStringLiteral("text")).toString()),
                    Timecode::from_frames(cursor, fps),
                    Timecode::from_frames(seg_end_f, fps)
                });
                cursor = seg_end_f;
            }
            if (!spec.segments.empty() &&
                spec.segments.back().end.to_frames(fps) <= spec.segments.front().start.to_frames(fps)) {
                spec.segments.back().end = Timecode::from_frames(spec.segments.front().start.to_frames(fps) + 2, fps);
            }
            if (!spec.segments.empty()) specs.push_back(std::move(spec));
        }
    } else if (mime->hasText()) {
        // External plain-text paste directly onto the Rythmo band!
        QString raw_txt = mime->text().trimmed();
        if (raw_txt.isEmpty()) return;
        raw_txt.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
        raw_txt.replace(QLatin1Char('\n'), QLatin1Char(' '));
        const qint64 auto_dur_ms = std::clamp<qint64>(static_cast<qint64>(raw_txt.size()) * 65, 1300, 5500);
        const std::string role_id = document_->roles().empty()
            ? ensureOrCreateRole(*document_, QStringLiteral("__new__"), QStringLiteral("Voix"))
            : document_->roles().front().id;
        SyncLineSpec spec;
        spec.role_id = role_id;
        spec.track = clamped_track;
        const std::int64_t end_f = std::max<std::int64_t>(anchor_frame + 2, anchor_frame + ms_to_frames(auto_dur_ms));
        spec.segments.push_back({
            as_utf8(raw_txt),
            Timecode::from_frames(anchor_frame, fps),
            Timecode::from_frames(end_f, fps)
        });
        specs.push_back(std::move(spec));
    }

    if (specs.empty()) return;

    try {
        const Timecode first_pasted_tc = specs.front().segments.front().start;
        const int pasted_track = specs.front().track;
        const std::size_t count = document_->add_lines_batch(specs, false, -1);
        selected_timeline_track_ = pasted_track;
        updateTrackPills();
        if (lines_search_edit_) lines_search_edit_->clear();
        setDirty(true);
        refreshTable();
        refreshTimeline();

        // Select the pasted cue(s) so the user immediately sees them highlighted!
        int first_pasted_row = -1;
        for (int i = 0; i < static_cast<int>(document_->lines().size()); ++i) {
            const auto& ln = document_->lines()[static_cast<std::size_t>(i)];
            if (ln.track == pasted_track && !ln.lipsyncs.empty() && ln.lipsyncs.front().timecode == first_pasted_tc) {
                first_pasted_row = i;
                break;
            }
        }
        if (first_pasted_row >= 0) {
            if (lines_table_ && first_pasted_row < lines_table_->rowCount()) {
                lines_table_->selectRow(first_pasted_row);
                lines_table_->scrollToItem(lines_table_->item(first_pasted_row, 4));
            }
            if (timeline_) {
                timeline_->setExtraSelectedLines({});
                timeline_->setSelection(first_pasted_row, pasted_track);
            }
        }

        status_label_->setText(count == 1
            ? QStringLiteral("Réplique collée sur la Piste %1 à %2.")
                  .arg(pasted_track + 1).arg(as_qstr(first_pasted_tc.format()))
            : QStringLiteral("%1 répliques collées à partir de %2.")
                  .arg(static_cast<qulonglong>(count)).arg(as_qstr(first_pasted_tc.format())));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, QStringLiteral("Collage impossible"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::pasteClipboard() {
    pasteClipboardAt(selected_timeline_track_, current_position_ms_);
}

void MainWindow::duplicateSelection(bool force_whole_line) {
    if (timeline_ && timeline_->isEditingText()) return;
    if (!document_ || document_->lines().empty()) return;

    // Save current system clipboard, use copy + paste right after selection end, then restore clipboard?
    // Even better: keep the duplicated item in clipboard too (standard NLE behavior) and paste right after max_end + 2 frames!
    std::vector<int> selected_rows;
    if (timeline_) {
        if (timeline_->selectedLine() >= 0) selected_rows.push_back(timeline_->selectedLine());
        for (int extra : timeline_->extraSelectedLines()) selected_rows.push_back(extra);
    }
    if (lines_table_ && lines_table_->selectionModel()) {
        for (const QModelIndex& idx : lines_table_->selectionModel()->selectedRows()) {
            selected_rows.push_back(idx.row());
        }
    }
    std::sort(selected_rows.begin(), selected_rows.end());
    selected_rows.erase(std::unique(selected_rows.begin(), selected_rows.end()), selected_rows.end());
    if (selected_rows.empty()) return;

    const int fps = document_->fps();
    const std::int64_t base_frames = video_start_.to_frames(fps);
    std::int64_t max_end_frame = base_frames;
    int target_track = selected_timeline_track_;

    const bool dup_sub = !force_whole_line &&
        selected_rows.size() == 1 &&
        timeline_ &&
        timeline_->extraSelectedLines().empty() &&
        timeline_->selectedLine() == selected_rows.front() &&
        timeline_->selectedLineCueCount() > 1 &&
        timeline_->selectedCue() >= 0;

    if (dup_sub) {
        const auto& line = document_->lines()[static_cast<std::size_t>(selected_rows.front())];
        target_track = std::clamp(line.track, 0, 3);
        const auto [first_seg, seg_count] = timeline_->selectedCueSegmentRange();
        const std::size_t end_seg = std::min(line.text_segments.size(), first_seg + seg_count);
        if (end_seg > 0 && line.text_segments[end_seg - 1].end) {
            max_end_frame = line.text_segments[end_seg - 1].end->to_frames(fps);
        } else if (!line.lipsyncs.empty()) {
            max_end_frame = line.lipsyncs.back().timecode.to_frames(fps);
        }
    } else {
        for (int r : selected_rows) {
            if (r < 0 || r >= static_cast<int>(document_->lines().size())) continue;
            const auto& ln = document_->lines()[static_cast<std::size_t>(r)];
            target_track = std::clamp(ln.track, 0, 3);
            if (!ln.lipsyncs.empty()) {
                max_end_frame = std::max(max_end_frame, ln.lipsyncs.back().timecode.to_frames(fps));
            }
        }
    }

    copySelection(force_whole_line);
    const std::int64_t dest_rel_frames = std::max<std::int64_t>(0, (max_end_frame + 2) - base_frames);
    const qint64 dest_ms = static_cast<qint64>(std::llround(static_cast<long double>(dest_rel_frames) * 1000.0L / fps));
    pasteClipboardAt(target_track, dest_ms);
}

namespace {
std::vector<int> gatherSelectedRows(const DetxDocument* doc,
                                    const RhythmTimelineWidget* timeline,
                                    const QTableWidget* table) {
    std::vector<int> rows;
    if (!doc) return rows;
    if (timeline) {
        if (timeline->selectedLine() >= 0) rows.push_back(timeline->selectedLine());
        for (int extra : timeline->extraSelectedLines()) rows.push_back(extra);
    }
    if (table && table->selectionModel()) {
        for (const QModelIndex& idx : table->selectionModel()->selectedRows()) {
            rows.push_back(idx.row());
        }
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    rows.erase(
        std::remove_if(rows.begin(), rows.end(), [&](int r) {
            return r < 0 || r >= static_cast<int>(doc->lines().size());
        }),
        rows.end());
    return rows;
}
} // namespace

std::vector<int> MainWindow::moveLinesSelection(const std::vector<int>& rows,
                                                qint64 delta_ms,
                                                int track_delta,
                                                int explicit_track) {
    if (!document_ || rows.empty()) return rows;
    const int fps = document_->fps();
    const std::int64_t frame_delta = static_cast<std::int64_t>(
        std::llround(static_cast<long double>(delta_ms) * fps / 1000.0L));

    std::vector<std::size_t> indices;
    indices.reserve(rows.size());
    for (int r : rows) {
        if (r >= 0 && r < static_cast<int>(document_->lines().size())) {
            indices.push_back(static_cast<std::size_t>(r));
        }
    }
    if (indices.empty()) return {};

    try {
        const auto updated = document_->move_lines(indices, frame_delta, track_delta, explicit_track);
        std::vector<int> out;
        out.reserve(updated.size());
        for (std::size_t u : updated) out.push_back(static_cast<int>(u));

        setDirty(true);
        if (frame_delta == 0) {
            // Fast O(K) track-only update: zero pixmap invalidation, instant 120Hz lane switching!
            if (lines_table_) {
                const QSignalBlocker blocker(lines_table_);
                for (int r : out) {
                    if (r >= 0 && r < lines_table_->rowCount() && lines_table_->item(r, 3)) {
                        const int tr = std::clamp(document_->lines()[static_cast<std::size_t>(r)].track, 0, 3);
                        lines_table_->item(r, 3)->setData(Qt::UserRole, tr);
                        lines_table_->item(r, 3)->setText(QStringLiteral("P%1").arg(tr + 1));
                    }
                }
            }
            if (timeline_) timeline_->updateLinesTrackFast(out, -1);
            if (!out.empty()) {
                selected_timeline_track_ = std::clamp(
                    document_->lines()[static_cast<std::size_t>(out.back())].track, 0, 3);
                updateTrackPills();
            }
            status_label_->setText(out.size() == 1
                ? QStringLiteral("Réplique déplacée sur la Piste %1.").arg(selected_timeline_track_ + 1)
                : QStringLiteral("%1 répliques déplacées sur la Piste %2.")
                      .arg(static_cast<qulonglong>(out.size())).arg(selected_timeline_track_ + 1));
        } else {
            refreshTable();
            refreshTimeline();
            if (!out.empty() && timeline_) {
                selected_timeline_track_ = std::clamp(
                    document_->lines()[static_cast<std::size_t>(out.back())].track, 0, 3);
                updateTrackPills();
                timeline_->setSelection(out.back(), selected_timeline_track_);
                if (out.size() > 1) {
                    timeline_->setExtraSelectedLines(std::vector<int>(out.begin(), out.end() - 1));
                }
            }
        }
        return out;
    } catch (const std::exception& error) {
        status_label_->setText(QStringLiteral("Déplacement impossible : ") + QString::fromUtf8(error.what()));
        return rows;
    }
}

void MainWindow::mergeSelectedLines() {
    if (timeline_ && timeline_->isEditingText()) timeline_->commitOrCancelEdit(true);
    if (!document_) return;
    const std::vector<int> rows = gatherSelectedRows(document_.get(), timeline_, lines_table_);
    if (rows.empty()) {
        status_label_->setText(QStringLiteral("Sélectionnez au moins deux répliques (ou une réplique scindée) à fusionner."));
        return;
    }
    if (rows.size() == 1 && document_->lines()[static_cast<std::size_t>(rows[0])].text_segments.size() <= 1) {
        status_label_->setText(QStringLiteral("Sélectionnez plusieurs répliques (Maj+Clic, ⌘+Clic ou lasso) pour les fusionner."));
        return;
    }
    std::vector<std::size_t> indices;
    indices.reserve(rows.size());
    for (int r : rows) indices.push_back(static_cast<std::size_t>(r));

    try {
        const int merged_row = document_->merge_lines(indices);
        if (merged_row < 0) return;
        if (timeline_) timeline_->setExtraSelectedLines({});
        setDirty(true);
        refreshTable();
        refreshTimeline();
        if (merged_row < static_cast<int>(document_->lines().size())) {
            const int tr = std::clamp(document_->lines()[static_cast<std::size_t>(merged_row)].track, 0, 3);
            selected_timeline_track_ = tr;
            updateTrackPills();
            if (lines_table_ && merged_row < lines_table_->rowCount()) {
                lines_table_->selectRow(merged_row);
                lines_table_->scrollToItem(lines_table_->item(merged_row, 4));
            }
            if (timeline_) timeline_->setSelection(merged_row, tr);
        }
        status_label_->setText(rows.size() > 1
            ? QStringLiteral("%1 répliques fusionnées en une seule.").arg(static_cast<qulonglong>(rows.size()))
            : QStringLiteral("Morceaux de la réplique réunifiés."));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, QStringLiteral("Fusion impossible"), QString::fromUtf8(error.what()));
    }
}

void MainWindow::assignRoleToSelection(const std::string& role_id) {
    if (!document_ || role_id.empty()) return;
    const std::vector<int> rows = gatherSelectedRows(document_.get(), timeline_, lines_table_);
    if (rows.empty()) return;

    QString role_display;
    for (const auto& r : document_->roles()) {
        if (r.id == role_id) { role_display = as_qstr(r.name); break; }
    }
    for (int r : rows) {
        auto& ln = document_->lines()[static_cast<std::size_t>(r)];
        ln.role_id = role_id;
        if (ln.element) ln.element->set_attribute("role", role_id);
    }
    setDirty(true);
    refreshTable();
    refreshTimeline();
    if (!rows.empty() && timeline_) {
        timeline_->setSelection(rows.back(), selected_timeline_track_);
        if (rows.size() > 1) {
            timeline_->setExtraSelectedLines(std::vector<int>(rows.begin(), rows.end() - 1));
        }
    }
    status_label_->setText(rows.size() == 1
        ? QStringLiteral("Personnage défini sur « %1 ».").arg(role_display)
        : QStringLiteral("Personnage « %1 » attribué à %2 répliques.")
              .arg(role_display).arg(static_cast<qulonglong>(rows.size())));
}

void MainWindow::trimSelectedCueToPlayhead(bool is_entry) {
    if (!document_) return;
    const std::vector<int> rows = gatherSelectedRows(document_.get(), timeline_, lines_table_);
    if (rows.empty()) return;
    const int row = rows.back();
    auto& line = document_->lines()[static_cast<std::size_t>(row)];
    if (line.lipsyncs.size() < 2) return;

    const int fps = document_->fps();
    const Timecode target_tc = currentTimecode();
    const std::int64_t target_f = target_tc.to_frames(fps);

    try {
        if (is_entry) {
            const std::int64_t next_bound = line.lipsyncs[1].timecode.to_frames(fps);
            if (target_f >= next_bound) {
                status_label_->setText(QStringLiteral("Le curseur doit se trouver avant la fin de la réplique pour caler l’entrée."));
                return;
            }
            document_->set_lipsync_timecode(line.lipsyncs.front(), target_tc);
        } else {
            const std::int64_t prev_bound = line.lipsyncs[line.lipsyncs.size() - 2].timecode.to_frames(fps);
            if (target_f <= prev_bound) {
                status_label_->setText(QStringLiteral("Le curseur doit se trouver après le début de la réplique pour caler la sortie."));
                return;
            }
            document_->set_lipsync_timecode(line.lipsyncs.back(), target_tc);
        }
        setDirty(true);
        updateTableRow(row);
        if (timeline_) timeline_->updateLineCache(row);
        status_label_->setText(is_entry
            ? QStringLiteral("Entrée de la réplique calée au curseur (%1).").arg(as_qstr(target_tc.format()))
            : QStringLiteral("Sortie de la réplique calée au curseur (%1).").arg(as_qstr(target_tc.format())));
    } catch (const std::exception& error) {
        status_label_->setText(QStringLiteral("Calage impossible : ") + QString::fromUtf8(error.what()));
    }
}

void MainWindow::triggerStudioPreRoll() {
    if (!player_) return;
    qint64 target_ms = std::max<qint64>(0, current_position_ms_ - 2200);
    if (document_ && timeline_) {
        const auto rows = gatherSelectedRows(document_.get(), timeline_, lines_table_);
        if (!rows.empty()) {
            const auto& ln = document_->lines()[static_cast<std::size_t>(rows.front())];
            if (!ln.lipsyncs.empty()) {
                const qint64 cue_start_ms = timeline_->positionForTimecode(ln.lipsyncs.front().timecode);
                target_ms = std::max<qint64>(0, cue_start_ms - 2000);
            }
        }
    }
    player_->setPlaybackRate(1.0);
    seekTimeline(target_ms);
    if (player_->playbackState() != QMediaPlayer::PlayingState && !video_path_.isEmpty()) {
        togglePlayPause();
    }
    status_label_->setText(QStringLiteral("Pré-roll Studio (-2,0 s) · Lecture"));
}

QString MainWindow::stemsCacheDirForVideo(const QString& source_path) const {
    if (source_path.isEmpty()) return {};
    const QFileInfo info(source_path);
    if (!info.exists() || !info.isFile()) return {};
    QString base_data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base_data.isEmpty()) {
        base_data = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    }
    if (base_data.isEmpty()) return {};
    const QString stems_root = QDir(base_data).filePath(QStringLiteral("stems_cache"));
    const QString canonical = info.canonicalFilePath().isEmpty()
        ? info.absoluteFilePath()
        : info.canonicalFilePath();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(canonical.toUtf8());
    hash.addData(QByteArrayView("|", 1));
    hash.addData(QByteArray::number(info.size()));
    hash.addData(QByteArrayView("|", 1));
    hash.addData(QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
    hash.addData(QByteArrayView("|rythmo-stems-v1", 16));
    return QDir(stems_root).filePath(
        QStringLiteral("stems-%1").arg(QString::fromLatin1(hash.result().toHex().left(24))));
}

void MainWindow::clearSeparatedStems() {
    if (me_stem_player_) {
        me_stem_player_->stop();
        me_stem_player_->setSource(QUrl{});
    }
    if (vocals_stem_player_) {
        vocals_stem_player_->stop();
        vocals_stem_player_->setSource(QUrl{});
    }
    me_stem_path_.clear();
    vocals_stem_path_.clear();
    audio_monitor_mode_ = AudioMonitorMode::Original;
    applyAudioRouting();
}

void MainWindow::attachSeparatedStems(const QString& me_path, const QString& vocals_path, bool announce) {
    const QFileInfo me_info(me_path);
    const QFileInfo voc_info(vocals_path);
    const bool valid_me = !me_path.isEmpty() && me_info.isFile() && me_info.size() > 1024;
    const bool valid_voc = !vocals_path.isEmpty() && voc_info.isFile() && voc_info.size() > 1024;

    if (valid_me) {
        const QString abs_me = me_info.absoluteFilePath();
        if (me_stem_path_ != abs_me) {
            me_stem_path_ = abs_me;
            if (me_stem_player_) {
                me_stem_player_->stop();
                me_stem_player_->setSource(QUrl::fromLocalFile(me_stem_path_));
            }
        }
    }
    if (valid_voc) {
        const QString abs_voc = voc_info.absoluteFilePath();
        if (vocals_stem_path_ != abs_voc) {
            vocals_stem_path_ = abs_voc;
            if (vocals_stem_player_) {
                vocals_stem_player_->stop();
                vocals_stem_player_->setSource(QUrl::fromLocalFile(vocals_stem_path_));
            }
        }
    }

    applyAudioRouting();
    QTimer::singleShot(0, this, [this] {
        syncStemPlayersPosition(current_position_ms_, true);
        syncStemPlayersTransport();
        applyAudioRouting();
    });

    if (announce && status_label_ && (!me_stem_path_.isEmpty() || !vocals_stem_path_.isEmpty())) {
        status_label_->setText(
            QStringLiteral("Pistes audio prêtes · Basculez entre « Avec voix » et « Sans voix » d’un clic ou avec la touche V."));
    }
}

void MainWindow::discoverStemsForVideo(const QString& source_path) {
    if (source_path.isEmpty()) return;
    QString found_me;
    QString found_vocals;

    // 1. Check deterministic per-video lossless stem cache
    const QString cache_dir = stemsCacheDirForVideo(source_path);
    if (!cache_dir.isEmpty()) {
        const QString cached_me = QDir(cache_dir).filePath(QStringLiteral("me.wav"));
        const QString cached_voc = QDir(cache_dir).filePath(QStringLiteral("vocals.wav"));
        if (QFileInfo(cached_me).size() > 1024) found_me = cached_me;
        if (QFileInfo(cached_voc).size() > 1024) found_vocals = cached_voc;

        if (found_me.isEmpty()) {
            QFile ext_link(QDir(cache_dir).filePath(QStringLiteral("external_me_link.txt")));
            if (ext_link.open(QIODevice::ReadOnly | QIODevice::Text)) {
                const QString linked = QString::fromUtf8(ext_link.readAll()).trimmed();
                if (!linked.isEmpty() && QFileInfo(linked).size() > 1024) {
                    found_me = linked;
                }
            }
        }
    }

    // 2. Fallback: discover sibling stems in video directory, Stems_Rythmo, or default output directory
    if (found_me.isEmpty() || found_vocals.isEmpty()) {
        const QFileInfo src_info(source_path);
        const QString base = src_info.completeBaseName();
        const QString app_out = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                    .filePath(QStringLiteral("output"));
        const QStringList search_dirs{
            src_info.absolutePath(),
            QDir(src_info.absolutePath()).filePath(QStringLiteral("Stems_Rythmo")),
            app_out
        };
        const QStringList audio_exts{
            QStringLiteral("*.wav"), QStringLiteral("*.flac"),
            QStringLiteral("*.m4a"), QStringLiteral("*.mp3"), QStringLiteral("*.ogg")
        };
        for (const QString& dir_path : search_dirs) {
            QDir d(dir_path);
            if (!d.exists()) continue;
            const QFileInfoList files = d.entryInfoList(audio_exts, QDir::Files, QDir::Time);
            for (const QFileInfo& f : files) {
                if (f.size() <= 1024) continue;
                const QString stem_name = f.completeBaseName();
                if (!stem_name.contains(base, Qt::CaseInsensitive)) continue;
                if (found_me.isEmpty() &&
                    (stem_name.endsWith(QStringLiteral("_M-E"), Qt::CaseInsensitive) ||
                     stem_name.endsWith(QStringLiteral("_SansVoix"), Qt::CaseInsensitive) ||
                     stem_name.endsWith(QStringLiteral("_Instrumental"), Qt::CaseInsensitive))) {
                    found_me = f.absoluteFilePath();
                } else if (found_vocals.isEmpty() &&
                           (stem_name.endsWith(QStringLiteral("_Voix"), Qt::CaseInsensitive) ||
                            stem_name.endsWith(QStringLiteral("_Vocals"), Qt::CaseInsensitive))) {
                    found_vocals = f.absoluteFilePath();
                }
            }
            if (!found_me.isEmpty() && !found_vocals.isEmpty()) break;
        }
    }

    if (!found_me.isEmpty() || !found_vocals.isEmpty()) {
        attachSeparatedStems(found_me, found_vocals, false);
    } else {
        applyAudioRouting();
    }
}

void MainWindow::applyAudioRouting() {
    const int slider_val = volume_slider_ ? std::clamp(volume_slider_->value(), 0, 100) : 100;
    const float vol = slider_val / 100.0f;

    AudioMonitorMode eff = AudioMonitorMode::Original;
    if (audio_monitor_mode_ == AudioMonitorMode::Instrumental && !me_stem_path_.isEmpty()) {
        eff = AudioMonitorMode::Instrumental;
    } else if (audio_monitor_mode_ == AudioMonitorMode::VocalsOnly && !vocals_stem_path_.isEmpty()) {
        eff = AudioMonitorMode::VocalsOnly;
    }
    audio_monitor_mode_ = eff;

    if (audio_output_) {
        audio_output_->setVolume(vol);
        audio_output_->setMuted(user_audio_muted_ || eff != AudioMonitorMode::Original);
    }
    if (me_stem_audio_) {
        me_stem_audio_->setVolume(vol);
        me_stem_audio_->setMuted(user_audio_muted_ || eff != AudioMonitorMode::Instrumental);
    }
    if (vocals_stem_audio_) {
        vocals_stem_audio_->setVolume(vol);
        vocals_stem_audio_->setMuted(user_audio_muted_ || eff != AudioMonitorMode::VocalsOnly);
    }

    const bool has_stems = !me_stem_path_.isEmpty() || !vocals_stem_path_.isEmpty();

    if (audio_mode_button_) {
        if (!has_stems) {
            audio_mode_button_->setText(QStringLiteral("Avec voix"));
            audio_mode_button_->setStyleSheet(QStringLiteral(
                "QPushButton { background: #1A1A20; border: 1px solid #2D2D36; border-radius: 6px;"
                " color: #A1A1AA; padding: 3px 10px; font-size: 9.2pt; font-weight: 500; }"
                "QPushButton:hover { background: #24242C; color: #F4F4F6; border-color: #3F3F4C; }"));
            audio_mode_button_->setToolTip(QStringLiteral(
                "Écoute : Audio d’origine (Avec voix)\n"
                "Cliquer (ou touche V) pour extraire les voix IA et débloquer l’écoute Sans voix (M&E)\n"
                "Clic droit : lier une piste Sans voix existante"));
        } else if (eff == AudioMonitorMode::Original) {
            audio_mode_button_->setText(QStringLiteral("Avec voix"));
            audio_mode_button_->setStyleSheet(QStringLiteral(
                "QPushButton { background: #202028; border: 1px solid #3E3E4B; border-radius: 6px;"
                " color: #F4F4F6; padding: 3px 10px; font-size: 9.2pt; font-weight: 600; }"
                "QPushButton:hover { background: #2A2A35; border-color: #60A5FA; color: #FFFFFF; }"));
            audio_mode_button_->setToolTip(QStringLiteral(
                "Écoute active : AVEC VOIX (Audio complet)\n"
                "Clic gauche ou touche V : passer instantanément en SANS VOIX\n"
                "Clic droit : Voix seules / gérer les pistes"));
        } else if (eff == AudioMonitorMode::Instrumental) {
            audio_mode_button_->setText(QStringLiteral("Sans voix"));
            audio_mode_button_->setStyleSheet(QStringLiteral(
                "QPushButton { background: #102A20; border: 1px solid #10B981; border-radius: 6px;"
                " color: #6EE7B7; padding: 3px 10px; font-size: 9.2pt; font-weight: 700; }"
                "QPushButton:hover { background: #143629; border-color: #34D399; color: #A7F3D0; }"));
            audio_mode_button_->setToolTip(QStringLiteral(
                "Écoute active : SANS VOIX (M&E / Instrumental)\n"
                "Clic gauche ou touche V : revenir instantanément à l’audio AVEC VOIX\n"
                "Clic droit : Voix seules / gérer les pistes"));
        } else {
            audio_mode_button_->setText(QStringLiteral("Voix seules"));
            audio_mode_button_->setStyleSheet(QStringLiteral(
                "QPushButton { background: #2B2110; border: 1px solid #F59E0B; border-radius: 6px;"
                " color: #FDE68A; padding: 3px 10px; font-size: 9.2pt; font-weight: 700; }"
                "QPushButton:hover { background: #382B14; border-color: #FBBF24; color: #FEF3C7; }"));
            audio_mode_button_->setToolTip(QStringLiteral(
                "Écoute active : VOIX SEULES (idéal pour la détection labiale)\n"
                "Clic gauche ou touche V : revenir à l’audio AVEC VOIX\n"
                "Clic droit : passer en Sans voix / gérer les pistes"));
        }
    }

    if (strip_extract_voice_button_) {
        if (!has_stems) {
            strip_extract_voice_button_->setText(QStringLiteral("Extraire voix…"));
            strip_extract_voice_button_->setStyleSheet(QStringLiteral(
                "QPushButton#ghostButton { color: #6EE7B7; font-weight: 600; }"
                "QPushButton#ghostButton:hover { background: #142B23; color: #A7F3D0; }"));
            strip_extract_voice_button_->setToolTip(QStringLiteral(
                "Extraire les voix de la vidéo (IA RoFormer) pour switcher entre Avec voix et Sans voix (touche V)"));
        } else if (eff == AudioMonitorMode::Original) {
            strip_extract_voice_button_->setText(QStringLiteral("Audio : Avec voix ⇄"));
            strip_extract_voice_button_->setStyleSheet(QStringLiteral(
                "QPushButton#ghostButton { background: #202028; border: 1px solid #3B3B48; color: #E4E4E7; font-weight: 600; padding: 2px 9px; border-radius: 6px; }"
                "QPushButton#ghostButton:hover { background: #2A2A35; border-color: #60A5FA; color: #FFFFFF; }"));
            strip_extract_voice_button_->setToolTip(QStringLiteral(
                "Cliquer (ou touche V) pour basculer sur l’audio SANS VOIX · Clic droit : Voix seules & options"));
        } else if (eff == AudioMonitorMode::Instrumental) {
            strip_extract_voice_button_->setText(QStringLiteral("Audio : Sans voix ⇄"));
            strip_extract_voice_button_->setStyleSheet(QStringLiteral(
                "QPushButton#ghostButton { background: #102A20; border: 1px solid #10B981; color: #6EE7B7; font-weight: 700; padding: 2px 9px; border-radius: 6px; }"
                "QPushButton#ghostButton:hover { background: #15372A; border-color: #34D399; color: #A7F3D0; }"));
            strip_extract_voice_button_->setToolTip(QStringLiteral(
                "Écoute active : SANS VOIX · Cliquer (ou touche V) pour réécouter AVEC VOIX · Clic droit : options"));
        } else {
            strip_extract_voice_button_->setText(QStringLiteral("Audio : Voix seules ⇄"));
            strip_extract_voice_button_->setStyleSheet(QStringLiteral(
                "QPushButton#ghostButton { background: #2B2110; border: 1px solid #F59E0B; color: #FDE68A; font-weight: 700; padding: 2px 9px; border-radius: 6px; }"
                "QPushButton#ghostButton:hover { background: #382B14; border-color: #FBBF24; color: #FEF3C7; }"));
            strip_extract_voice_button_->setToolTip(QStringLiteral(
                "Écoute active : VOIX SEULES · Cliquer (ou touche V) pour revenir AVEC VOIX · Clic droit : options"));
        }
    }
}

void MainWindow::syncStemPlayersPosition(qint64 target_ms, bool force) {
    const qint64 clamped_base = std::max<qint64>(0, target_ms);
    for (QMediaPlayer* stem : {me_stem_player_, vocals_stem_player_}) {
        if (!stem || stem->source().isEmpty() ||
            stem->mediaStatus() == QMediaPlayer::NoMedia ||
            stem->mediaStatus() == QMediaPlayer::LoadingMedia) {
            continue;
        }
        const qint64 dur = stem->duration();
        const qint64 target = dur > 0 ? std::min(clamped_base, dur) : clamped_base;
        if (force || std::abs(stem->position() - target) > 35) {
            stem->setPosition(target);
        }
    }
}

void MainWindow::syncStemPlayersTransport() {
    if (!player_) return;
    const auto main_state = player_->playbackState();
    const qreal main_rate = player_->playbackRate();
    const qint64 ref_pos = (main_state == QMediaPlayer::PlayingState)
        ? player_->position()
        : current_position_ms_;

    for (QMediaPlayer* stem : {me_stem_player_, vocals_stem_player_}) {
        if (!stem || stem->source().isEmpty() ||
            stem->mediaStatus() == QMediaPlayer::NoMedia ||
            stem->mediaStatus() == QMediaPlayer::LoadingMedia) {
            continue;
        }
        if (std::abs(stem->playbackRate() - main_rate) > 0.01) {
            stem->setPlaybackRate(main_rate);
        }
        if (main_state == QMediaPlayer::PlayingState) {
            const qint64 dur = stem->duration();
            const qint64 target = dur > 0 ? std::min(std::max<qint64>(0, ref_pos), dur) : std::max<qint64>(0, ref_pos);
            if (std::abs(stem->position() - target) > 35) {
                stem->setPosition(target);
            }
            if (stem->playbackState() != QMediaPlayer::PlayingState) {
                stem->play();
            }
        } else if (main_state == QMediaPlayer::PausedState) {
            if (stem->playbackState() == QMediaPlayer::PlayingState) {
                stem->pause();
            }
            const qint64 dur = stem->duration();
            const qint64 target = dur > 0 ? std::min(std::max<qint64>(0, current_position_ms_), dur) : std::max<qint64>(0, current_position_ms_);
            if (std::abs(stem->position() - target) > 20) {
                stem->setPosition(target);
            }
        } else {
            if (stem->playbackState() != QMediaPlayer::StoppedState) {
                stem->stop();
            }
        }
    }
}

void MainWindow::setAudioMonitorMode(AudioMonitorMode mode, bool announce) {
    if (mode == AudioMonitorMode::Instrumental && me_stem_path_.isEmpty()) {
        openVoiceSeparation(true);
        return;
    }
    if (mode == AudioMonitorMode::VocalsOnly && vocals_stem_path_.isEmpty()) {
        openVoiceSeparation(true);
        return;
    }
    audio_monitor_mode_ = mode;
    if (player_) {
        const qint64 ref_ms = (player_->playbackState() == QMediaPlayer::PlayingState)
            ? player_->position()
            : current_position_ms_;
        syncStemPlayersPosition(ref_ms, false);
        syncStemPlayersTransport();
    }
    applyAudioRouting();
    if (announce && status_label_) {
        if (audio_monitor_mode_ == AudioMonitorMode::Original) {
            status_label_->setText(QStringLiteral("Écoute audio : Avec voix (VO complète)"));
        } else if (audio_monitor_mode_ == AudioMonitorMode::Instrumental) {
            status_label_->setText(QStringLiteral("Écoute audio : Sans voix (M&E / Instrumental)"));
        } else {
            status_label_->setText(QStringLiteral("Écoute audio : Voix seules (isolation vocale)"));
        }
    }
}

void MainWindow::toggleAudioMonitorMode() {
    if (video_path_.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Extraction de voix"),
            QStringLiteral("Ouvrez d’abord une vidéo dans l’éditeur avant d’extraire ou de basculer les voix."));
        return;
    }
    if (me_stem_path_.isEmpty()) {
        openVoiceSeparation(true);
        return;
    }
    if (audio_monitor_mode_ == AudioMonitorMode::Original) {
        setAudioMonitorMode(AudioMonitorMode::Instrumental, true);
    } else {
        setAudioMonitorMode(AudioMonitorMode::Original, true);
    }
}

bool MainWindow::promptLinkExternalInstrumental() {
    if (video_path_.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Piste Sans voix"),
            QStringLiteral("Associez d’abord une vidéo au projet avant de lier une piste audio Sans voix."));
        return false;
    }
    const QString start_dir = QFileInfo(video_path_).absolutePath();
    const QString picked = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("Choisir une piste audio Sans voix (M&E / Instrumental)"),
        start_dir,
        QStringLiteral("Fichiers audio (*.wav *.flac *.m4a *.aac *.mp3 *.ogg *.opus *.aiff);;Tous les fichiers (*.*)"));
    if (picked.isEmpty() || QFileInfo(picked).size() <= 1024) return false;

    const QString cache_dir = stemsCacheDirForVideo(video_path_);
    if (!cache_dir.isEmpty() && QDir().mkpath(cache_dir)) {
        QSaveFile link_file(QDir(cache_dir).filePath(QStringLiteral("external_me_link.txt")));
        if (link_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            link_file.write(QFileInfo(picked).absoluteFilePath().toUtf8());
            link_file.commit();
        }
    }
    attachSeparatedStems(picked, vocals_stem_path_, false);
    setAudioMonitorMode(AudioMonitorMode::Instrumental, true);
    return true;
}

void MainWindow::showAudioStemMenu(const QPoint& global_pos) {
    QMenu menu(this);
    const bool has_me = !me_stem_path_.isEmpty();
    const bool has_voc = !vocals_stem_path_.isEmpty();

    auto* act_orig = menu.addAction(QStringLiteral("Écouter : Avec voix (Audio d’origine)"));
    act_orig->setCheckable(true);
    act_orig->setChecked(audio_monitor_mode_ == AudioMonitorMode::Original);
    connect(act_orig, &QAction::triggered, this, [this] {
        setAudioMonitorMode(AudioMonitorMode::Original, true);
    });

    auto* act_me = menu.addAction(has_me
        ? QStringLiteral("Écouter : Sans voix (M&E / Instrumental)  [V]")
        : QStringLiteral("Écouter : Sans voix (extraire d’abord…)"));
    act_me->setCheckable(has_me);
    act_me->setChecked(has_me && audio_monitor_mode_ == AudioMonitorMode::Instrumental);
    connect(act_me, &QAction::triggered, this, [this] {
        setAudioMonitorMode(AudioMonitorMode::Instrumental, true);
    });

    if (has_voc) {
        auto* act_voc = menu.addAction(QStringLiteral("Écouter : Voix seules (isolation détection)"));
        act_voc->setCheckable(true);
        act_voc->setChecked(audio_monitor_mode_ == AudioMonitorMode::VocalsOnly);
        connect(act_voc, &QAction::triggered, this, [this] {
            setAudioMonitorMode(AudioMonitorMode::VocalsOnly, true);
        });
    }

    menu.addSeparator();
    auto* act_extract = menu.addAction(has_me
        ? QStringLiteral("Relancer l’extraction vocale IA (RoFormer)…")
        : QStringLiteral("Extraire les voix avec l’IA (RoFormer)…"));
    connect(act_extract, &QAction::triggered, this, [this] {
        openVoiceSeparation(true);
    });

    auto* act_link = menu.addAction(QStringLiteral("Lier un fichier audio Sans voix (M&E) existant…"));
    connect(act_link, &QAction::triggered, this, [this] {
        promptLinkExternalInstrumental();
    });

    if (has_me || has_voc) {
        const QString reveal_target = has_me ? QFileInfo(me_stem_path_).absolutePath()
                                             : QFileInfo(vocals_stem_path_).absolutePath();
        auto* act_reveal = menu.addAction(QStringLiteral("Afficher les pistes audio extraites…"));
        connect(act_reveal, &QAction::triggered, this, [reveal_target] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(reveal_target));
        });
    }

    menu.exec(global_pos);
}

} // namespace rythmo
