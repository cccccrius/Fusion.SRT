/* Fusion SRT (Qt5/Qt6) : réencodage vidéo avec incrustation de sous-titres */
#include <QApplication>
#include <QMainWindow>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QTextEdit>
#include <QPushButton>
#include <QCheckBox>
#include <QProgressBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QProcess>
#include <QSettings>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QDesktopServices>
#include <QUrl>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QFile>
#include <QTextStream>
#include <QEventLoop>
#include <QTimer>
#include "icon_png.h"
#include "firefox_dl.h"
#include <cstdio>
#include <cstring>

struct OptDef { const char *key; const char *label; const char *def; };
static const int NF = 11;
static const OptDef F[NF] = {
    {"global", "Options générales", "-loglevel error -stats"},
    {"style", "Style des sous-titres (force_style)",
     "Fontsize=12,OutlineColour=&H4D000000,BorderStyle=3,Outline=3,Shadow=0,MarginV=20"},
    {"vcodec", "Codec vidéo (-c:v)", "libsvtav1"},
    {"svt", "Paramètres SVT-AV1 (-svtav1-params)", "tune=0"},
    {"crf", "Qualité (-crf)", "40"},
    {"preset", "Preset (-preset)", "4"},
    {"pixfmt", "Format de pixel (-pix_fmt)", "yuv420p10le"},
    {"acodec", "Codec audio (-c:a)", "libmp3lame"},
    {"abitrate", "Débit audio (-b:a)", "64k"},
    {"extra", "Options supplémentaires", ""},
    {"output", "Fichier de sortie ({nom} = vidéo)", "subbed_{nom}_av1.mp4"},
};

static QStringList splitArgs(const QString &s) {
    QStringList out;
    QRegularExpression re("\"([^\"]*)\"|'([^']*)'|(\\S+)");
    auto it = re.globalMatch(s.trimmed());
    while (it.hasNext()) {
        auto m = it.next();
        if (!m.captured(1).isNull()) out << m.captured(1);
        else if (!m.captured(2).isNull()) out << m.captured(2);
        else out << m.captured(3);
    }
    return out;
}

static QString formatCmd(const QString &bin, const QStringList &args) {
    auto quote = [](const QString &a) {
        if (!a.isEmpty() && !a.contains(QRegularExpression("[^a-zA-Z0-9\\-_./:=]"))) return a;
        QString q = a;
        q.replace("'", "'\\''");
        return "'" + q + "'";
    };
    QStringList parts;
    parts << quote(bin);
    for (const auto &a : args) parts << quote(a);
    return parts.join(' ');
}

static QIcon createEmbeddedIcon() {
    QImage img = QImage::fromData(APP_ICON_PNG, static_cast<int>(APP_ICON_PNG_LEN), "PNG");
    QIcon icon;
    if (!img.isNull()) {
        const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
        for (int s : sizes) {
            icon.addPixmap(QPixmap::fromImage(img.scaled(s, s, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
        }
    }
    return icon;
}


static bool extractEmbeddedIconTo(const QString &destPath) {
    QFileInfo fi(destPath);
    QDir().mkpath(fi.absolutePath());
    QFile f(destPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    qint64 written = f.write(reinterpret_cast<const char *>(APP_ICON_PNG), static_cast<qint64>(APP_ICON_PNG_LEN));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                     QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return written == static_cast<qint64>(APP_ICON_PNG_LEN);
}

static void createDesktopShortcutSilently(const QString &appDir, QString *statusOut = nullptr) {
    const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    const QString hicolorRoot = home + "/.local/share/icons/hicolor";
    const QString userIconPath = hicolorRoot + "/256x256/apps/fusion-srt-qt.png";
    const QString localIconPath = appDir + "/icon.png";

    extractEmbeddedIconTo(localIconPath);
    extractEmbeddedIconTo(userIconPath);

    const QString userIndex = hicolorRoot + "/index.theme";
    if (!QFile::exists(userIndex) && QFile::exists("/usr/share/icons/hicolor/index.theme")) {
        QFile::copy("/usr/share/icons/hicolor/index.theme", userIndex);
    }

    const QString appsDir = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    QDir().mkpath(appsDir);
    const QString desktopPath = appsDir + "/fusion-srt-qt.desktop";
    const QString exe = QCoreApplication::applicationFilePath();

    QFile f(desktopPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream out(&f);
        out << "[Desktop Entry]\n"
            << "Type=Application\n"
            << "Version=1.0\n"
            << "Name=Fusion SRT (Qt)\n"
            << "Comment=Réencoder une vidéo et incruster des sous-titres\n"
            << "Exec=\"" << exe << "\"\n"
            << "Icon=" << userIconPath << "\n"
            << "Terminal=false\n"
            << "Categories=AudioVideo;Video;\n"
            << "StartupWMClass=fusion-srt-qt\n";
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                         QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                         QFileDevice::ReadOther | QFileDevice::ExeOther);
        QProcess::startDetached("update-desktop-database", QStringList() << appsDir);
        QProcess::startDetached("gtk-update-icon-cache", QStringList() << "-f" << "-t" << hicolorRoot);
        QProcess::startDetached("kbuildsycoca6", QStringList() << "--noincremental");
        if (statusOut) *statusOut = "Raccourci et icône générés : " + desktopPath;
    } else {
        if (statusOut) *statusOut = "Erreur : impossible d'écrire " + desktopPath;
    }
}

int main(int argc, char *argv[]) {
    if (argc == 3 && std::strcmp(argv[1], "--telecharger-ffmpeg") == 0) return ffdl_main(argv[2]);
    QApplication app(argc, argv);
    app.setApplicationName("fusion-srt-qt");
    app.setDesktopFileName("fusion-srt-qt");

    const QIcon appIcon = createEmbeddedIcon();
    app.setWindowIcon(appIcon);

    QString appDir = QCoreApplication::applicationDirPath();
    QString ffmpeg = appDir + "/lib/ffmpeg";
    if (QFileInfo(ffmpeg).isDir()) {
        if (QFileInfo::exists(ffmpeg + "/ffmpeg")) ffmpeg += "/ffmpeg";
        else if (QFileInfo::exists(ffmpeg + "/bin/ffmpeg")) ffmpeg += "/bin/ffmpeg";
    }

    // Assure la présence de l'icône utilisateur pour que la barre des tâches Wayland/KDE l'affiche immédiatement
    const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    if (!home.isEmpty()) {
        const QString userIcon = home + "/.local/share/icons/hicolor/256x256/apps/fusion-srt-qt.png";
        if (!QFile::exists(userIcon)) {
            extractEmbeddedIconTo(userIcon);
        }
    }

    QMainWindow win;
    win.setWindowTitle("Fusion SRT (Qt)");
    win.setWindowIcon(appIcon);
    win.resize(820, 620);

    auto *tabs = new QTabWidget(&win);
    win.setCentralWidget(tabs);

    // ---------- Onglet Fusion ----------
    auto *fusionTab = new QWidget();
    auto *fLayout = new QVBoxLayout(fusionTab);
    auto *fGrid = new QGridLayout();

    auto *videoEdit = new QLineEdit();
    auto *subsEdit = new QLineEdit("code.txt");
    auto *subsInfo = new QLabel();
    subsInfo->setWordWrap(true);
    auto *bv = new QPushButton("Parcourir…");
    auto *bs = new QPushButton("Parcourir…");

    fGrid->addWidget(new QLabel("Vidéo"), 0, 0);
    fGrid->addWidget(videoEdit, 0, 1);
    fGrid->addWidget(bv, 0, 2);
    fGrid->addWidget(new QLabel("Sous-titres"), 1, 0);
    fGrid->addWidget(subsEdit, 1, 1);
    fGrid->addWidget(bs, 1, 2);
    fGrid->addWidget(subsInfo, 2, 1, 1, 2);
    fLayout->addLayout(fGrid);

    auto *btnRow = new QHBoxLayout();
    auto *goBtn = new QPushButton("Fusionner");
    auto *stopBtn = new QPushButton("Arrêter");
    auto *openBtn = new QPushButton("Ouvrir");
    auto *helpBtn = new QPushButton("Aide");
    auto *subsCb = new QCheckBox("Sous-titres");
    subsCb->setChecked(true);
    stopBtn->setEnabled(false);
    openBtn->setEnabled(false);
    btnRow->addWidget(goBtn);
    btnRow->addWidget(stopBtn);
    btnRow->addWidget(openBtn);
    btnRow->addWidget(helpBtn);
    btnRow->addWidget(subsCb);
    btnRow->addStretch();
    fLayout->addLayout(btnRow);

    auto *bar = new QProgressBar();
    bar->setRange(0, 1000);
    bar->setValue(0);
    fLayout->addWidget(bar);

    auto *progLabel = new QLabel("En attente…");
    progLabel->setFont(QFont("monospace"));
    fLayout->addWidget(progLabel);

    fLayout->addWidget(new QLabel("Console :"));
    auto *logView = new QTextEdit();
    logView->setReadOnly(true);
    logView->setFontFamily("monospace");
    fLayout->addWidget(logView, 1);

    tabs->addTab(fusionTab, "Fusion");

    // ---------- Onglet Paramètres (réorganisé en grille 2 colonnes pour tout faire tenir) ----------
    auto *paramsTab = new QWidget();
    auto *pLayout = new QVBoxLayout(paramsTab);
    pLayout->setSpacing(6);
    pLayout->setContentsMargins(10, 10, 10, 10);

    auto *pGrid = new QGridLayout();
    pGrid->setVerticalSpacing(4);
    pGrid->setHorizontalSpacing(10);
    QLineEdit *optEdit[NF];

    QSettings settings(appDir + "/reglages.ini", QSettings::IniFormat);
    settings.beginGroup("options");
    for (int i = 0; i < NF; i++) {
        optEdit[i] = new QLineEdit(settings.value(F[i].key, QString::fromUtf8(F[i].def)).toString());
    }
    settings.endGroup();

    // Lignes pleine largeur (0..2) : Options générales, Style des sous-titres, Fichier de sortie
    pGrid->addWidget(new QLabel(QString::fromUtf8(F[0].label)), 0, 0);
    pGrid->addWidget(optEdit[0], 0, 1, 1, 3);

    pGrid->addWidget(new QLabel(QString::fromUtf8(F[1].label)), 1, 0);
    pGrid->addWidget(optEdit[1], 1, 1, 1, 3);

    pGrid->addWidget(new QLabel(QString::fromUtf8(F[10].label)), 2, 0);
    pGrid->addWidget(optEdit[10], 2, 1, 1, 3);

    // Lignes compactes en 2 colonnes (indices 2..9)
    const int pairedIndices[8] = {2, 3, 4, 5, 6, 7, 8, 9};
    for (int k = 0; k < 8; k++) {
        int idx = pairedIndices[k];
        int row = 3 + (k / 2);
        int col = (k % 2) * 2;
        pGrid->addWidget(new QLabel(QString::fromUtf8(F[idx].label)), row, col);
        pGrid->addWidget(optEdit[idx], row, col + 1);
    }
    pGrid->setColumnStretch(1, 1);
    pGrid->setColumnStretch(3, 1);
    pLayout->addLayout(pGrid);

    pLayout->addWidget(new QLabel("Commande ffmpeg :"));
    auto *cmdView = new QTextEdit();
    cmdView->setReadOnly(true);
    cmdView->setFontFamily("monospace");
    cmdView->setMinimumHeight(55);
    cmdView->setMaximumHeight(85);
    pLayout->addWidget(cmdView, 1);

    auto *pBtnRow = new QHBoxLayout();
    auto *resetBtn = new QPushButton("Valeurs d'origine");
    auto *instBtn = new QPushButton("Install ffmpeg");
    auto *shortBtn = new QPushButton("Créer raccourci");
    pBtnRow->addWidget(resetBtn);
    pBtnRow->addWidget(instBtn);
    pBtnRow->addWidget(shortBtn);
    pBtnRow->addStretch();
    pLayout->addLayout(pBtnRow);

    tabs->addTab(paramsTab, "Paramètres");

    // État interne
    QProcess *proc = nullptr;
    QProcess *extractProc = nullptr;
    QTemporaryDir *tmpDir = nullptr;
    QString partPath, finalOut, lastOutput, tmpSubName;
    double totalDur = 0.0;
    bool installingFfmpeg = false;
    bool autoMergeAfterInstall = false;
    bool cancelRequested = false;

    auto logLine = [&](const QString &msg) {
        if (!msg.trimmed().isEmpty()) logView->append(msg.trimmed());
    };

    auto buildCmd = [&](QStringList &args, QString &video, QString &subs, QString &out, QString &why) -> bool {
        args.clear(); video.clear(); subs.clear(); out.clear(); why.clear();
        QString v = videoEdit->text().trimmed();
        if (v.isEmpty()) { why = "Choisissez une vidéo."; return false; }
        QFileInfo vi(v);
        if (!vi.exists() || !vi.isFile()) { why = "Vidéo introuvable : " + v; return false; }
        video = vi.canonicalFilePath();
        QString dir = QFileInfo(video).absolutePath();

        if (subsCb->isChecked()) {
            QString s = subsEdit->text().trimmed();
            if (!s.isEmpty()) {
                QFileInfo si(QFileInfo(s).isRelative() ? dir + "/" + s : s);
                if (si.exists() && si.isFile()) subs = si.canonicalFilePath();
            }
        }

        QString stem = QFileInfo(video).completeBaseName();
        QString outTpl = optEdit[10]->text().trimmed();
        outTpl.replace("{nom}", stem);
        if (outTpl.isEmpty()) { why = "Le nom du fichier de sortie est vide."; return false; }
        out = QFileInfo(outTpl).isRelative() ? dir + "/" + outTpl : QFileInfo(outTpl).absoluteFilePath();
        if (out == video) { why = "La sortie ne peut pas être la vidéo d'origine."; return false; }

        args << "-y" << "-nostdin";
        args << splitArgs(optEdit[0]->text());
        args << "-i" << video;
        if (!subs.isEmpty()) {
            QString ext = QFileInfo(subs).suffix().toLower();
            if (ext != "ass" && ext != "ssa" && ext != "vtt") ext = "srt";
            tmpSubName = "subs." + ext;
            QString style = optEdit[1]->text().trimmed();
            if (style.contains('\'')) { why = "Le style ne doit pas contenir d'apostrophe."; return false; }
            QString flt = style.isEmpty()
                ? QString("subtitles=%1").arg(tmpSubName)
                : QString("subtitles=%1:force_style='%2'").arg(tmpSubName, style);
            args << "-filter_complex" << flt;
        }
        const QString vcodec = optEdit[2]->text().trimmed();
        auto addPair = [&](const char *flag, int idx) {
            QString val = optEdit[idx]->text().trimmed();
            if (val.isEmpty()) return;
            if (idx == 3 && vcodec != "libsvtav1") return;
            args << flag << val;
        };
        addPair("-c:v", 2); addPair("-svtav1-params", 3); addPair("-crf", 4);
        addPair("-preset", 5); addPair("-pix_fmt", 6); addPair("-c:a", 7); addPair("-b:a", 8);
        args << splitArgs(optEdit[9]->text());
        return true;
    };

    auto refresh = [&]() {
        QStringList args; QString video, subs, out, why;
        if (buildCmd(args, video, subs, out, why)) {
            cmdView->setPlainText(formatCmd(ffmpeg, args + QStringList{out}));
            subsInfo->setText(subs.isEmpty()
                ? "Fichier de sous-titres absent : réencodage SANS sous-titres."
                : "Sous-titres : " + subs);
        } else {
            cmdView->setPlainText(why);
            subsInfo->setText("");
        }
    };

    auto saveSettings = [&]() {
        QSettings st(appDir + "/reglages.ini", QSettings::IniFormat);
        st.beginGroup("options");
        for (int i = 0; i < NF; i++) st.setValue(F[i].key, optEdit[i]->text());
        st.endGroup();
        st.sync();
    };

    auto probeDuration = [&](const QString &video) -> double {
        QProcess p;
        p.start(ffmpeg, QStringList() << "-hide_banner" << "-i" << video);
        p.waitForFinished(10000);
        QString err = QString::fromUtf8(p.readAllStandardError());
        QRegularExpression re("Duration: (\\d+):(\\d+):(\\d+\\.\\d+)");
        auto m = re.match(err);
        if (m.hasMatch())
            return m.captured(1).toInt() * 3600.0 + m.captured(2).toInt() * 60.0 + m.captured(3).toDouble();
        return 0.0;
    };

    std::function<void(bool)> startMergeInternal;
    std::function<void(bool)> startInstallFfmpegInternal;

    // Téléchargement de FFmpeg par Firefox, dans un processus à part (même code que la version GTK)
    startInstallFfmpegInternal = [&](bool chainMerge) {
        if (proc || installingFfmpeg) return;
        installingFfmpeg = true;
        autoMergeAfterInstall = chainMerge;
        cancelRequested = false;
        tabs->setCurrentWidget(fusionTab);
        logView->clear();
        goBtn->setEnabled(false); stopBtn->setEnabled(true); openBtn->setEnabled(false); instBtn->setEnabled(false);
        bar->setRange(0, 0);

        extractProc = new QProcess(&win);
        extractProc->setProcessChannelMode(QProcess::MergedChannels);
        QObject::connect(extractProc, &QProcess::readyReadStandardOutput, [&]() {
            while (extractProc && extractProc->canReadLine())
                logLine(QString::fromUtf8(extractProc->readLine()).trimmed());
        });
        auto finishInstall = [&](bool success) {
            installingFfmpeg = false;
            extractProc->deleteLater();
            extractProc = nullptr;
            bar->setRange(0, 1000);
            bar->setValue(success ? 1000 : 0);
            goBtn->setEnabled(true); stopBtn->setEnabled(false); instBtn->setEnabled(true);
            refresh();
            const bool merge = success && autoMergeAfterInstall && !cancelRequested;
            autoMergeAfterInstall = false;
            if (cancelRequested) logLine("Installation arrêtée.");
            if (merge) startMergeInternal(true);
        };
        QObject::connect(extractProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                         [&, finishInstall](int code, QProcess::ExitStatus st) {
            finishInstall(st == QProcess::NormalExit && code == 0 && QFileInfo::exists(ffmpeg));
        });
        QObject::connect(extractProc, &QProcess::errorOccurred, [&, finishInstall](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) { logLine("[ERREUR] Lancement impossible."); finishInstall(false); }
        });
        extractProc->start(QCoreApplication::applicationFilePath(), {"--telecharger-ffmpeg", ffmpeg});
    };

    startMergeInternal = [&](bool skipReplacePrompt) {
        if (proc || installingFfmpeg) return;
        QStringList args; QString video, subs, out, why;
        if (!buildCmd(args, video, subs, out, why)) {
            QMessageBox::critical(&win, "Erreur", why);
            return;
        }
        if (!skipReplacePrompt && QFileInfo::exists(out)) {
            if (QMessageBox::question(&win, "Remplacer", "Remplacer le fichier existant ?\n" + out) != QMessageBox::Yes)
                return;
        }
        // Si ffmpeg n'est pas présent dans lib, télécharge silencieusement sans afficher d'erreur et enchaîne la fusion
        if (!QFileInfo::exists(ffmpeg)) {
            startInstallFfmpegInternal(true);
            return;
        }

        delete tmpDir;
        tmpDir = new QTemporaryDir();
        if (!tmpDir->isValid()) { logLine("Erreur : dossier temporaire impossible."); return; }
        if (!subs.isEmpty()) {
            if (!QFile::copy(subs, tmpDir->path() + "/" + tmpSubName)) { logLine("Erreur : impossible de lire les sous-titres."); return; }
        }
        QFileInfo oi(out);
        finalOut = out;
        partPath = oi.absolutePath() + "/" + oi.completeBaseName() + ".en-cours." + (oi.suffix().isEmpty() ? "mp4" : oi.suffix());
        totalDur = probeDuration(video);

        if (!skipReplacePrompt) logView->clear();
        logLine(formatCmd(ffmpeg, args + QStringList{out}));
        logLine(subs.isEmpty() ? "Fusion en cours, SANS sous-titres…" : "Fusion en cours…");
        saveSettings();

        args << partPath;
        proc = new QProcess(&win);
        proc->setWorkingDirectory(tmpDir->path());
        proc->setProcessChannelMode(QProcess::MergedChannels);
        QObject::connect(proc, &QProcess::readyReadStandardOutput, [&]() {
            if (!proc) return;
            QString chunk = QString::fromUtf8(proc->readAllStandardOutput());
            chunk.replace('\r', '\n');
            QRegularExpression tre("time=(\\d+):(\\d+):(\\d+\\.\\d+)");
            for (const auto &l : chunk.split('\n', Qt::SkipEmptyParts)) {
                QString t = l.trimmed();
                if (t.isEmpty() || t.startsWith("Svt[info]")) continue;
                if (t.startsWith("frame=") || t.startsWith("size=") || t.contains("time=")) {
                    progLabel->setText(t);
                    auto m = tre.match(t);
                    if (m.hasMatch() && totalDur > 0.0) {
                        double cur = m.captured(1).toInt() * 3600.0 + m.captured(2).toInt() * 60.0 + m.captured(3).toDouble();
                        int val = qBound(0, int((cur / totalDur) * 1000.0), 1000);
                        bar->setValue(val);
                    }
                } else {
                    logLine(t);
                }
            }
        });
        QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                         [&](int code, QProcess::ExitStatus st) {
            if (st == QProcess::NormalExit && code == 0 && QFileInfo::exists(partPath)) {
                // remplace d'un seul coup : l'ancien fichier survit si le renommage échoue
                if (std::rename(QFile::encodeName(partPath).constData(), QFile::encodeName(finalOut).constData()) == 0) {
                    lastOutput = finalOut;
                    bar->setValue(1000);
                    progLabel->setText("Encodage terminé.");
                    openBtn->setEnabled(true);
                    logLine("Terminé : " + finalOut);
                } else {
                    logLine("Erreur : impossible de renommer le fichier temporaire.");
                }
            } else {
                QFile::remove(partPath);
                progLabel->setText("Fusion arrêtée ou échouée.");
                logLine("Fusion arrêtée ou échouée.");
            }
            delete tmpDir; tmpDir = nullptr;
            goBtn->setEnabled(true); stopBtn->setEnabled(false); instBtn->setEnabled(true);
            proc->deleteLater(); proc = nullptr;
        });

        bar->setRange(0, 1000);
        bar->setValue(0);
        progLabel->setText("Démarrage de ffmpeg…");
        goBtn->setEnabled(false); stopBtn->setEnabled(true); openBtn->setEnabled(false); instBtn->setEnabled(false);
        proc->start(ffmpeg, args);
    };

    QObject::connect(bv, &QPushButton::clicked, [&]() {
        QString start = videoEdit->text().isEmpty() ? appDir : QFileInfo(videoEdit->text()).absolutePath();
        QString f = QFileDialog::getOpenFileName(&win, "Choisir la vidéo", start,
            "Vidéos (*.mp4 *.MP4 *.mkv *.MKV *.mov *.MOV *.avi *.webm *.m4v *.ts);;Tous (*)");
        if (!f.isEmpty()) videoEdit->setText(f);
    });
    QObject::connect(bs, &QPushButton::clicked, [&]() {
        QString start = videoEdit->text().isEmpty() ? appDir : QFileInfo(videoEdit->text()).absolutePath();
        QString f = QFileDialog::getOpenFileName(&win, "Choisir les sous-titres", start,
            "Sous-titres (*.txt *.srt *.ass *.ssa *.vtt);;Tous (*)");
        if (!f.isEmpty()) subsEdit->setText(f);
    });

    QObject::connect(subsCb, &QCheckBox::toggled, [&](bool checked) {
        goBtn->setText(checked ? "Fusionner" : "Réencoder");
        subsEdit->setEnabled(checked);
        bs->setEnabled(checked);
        refresh();
    });

    QObject::connect(videoEdit, &QLineEdit::textChanged, refresh);
    QObject::connect(subsEdit, &QLineEdit::textChanged, refresh);
    for (int i = 0; i < NF; i++) QObject::connect(optEdit[i], &QLineEdit::textChanged, refresh);

    QObject::connect(resetBtn, &QPushButton::clicked, [&]() {
        for (int i = 0; i < NF; i++) optEdit[i]->setText(QString::fromUtf8(F[i].def));
    });

    QObject::connect(shortBtn, &QPushButton::clicked, [&]() {
        QString msg;
        createDesktopShortcutSilently(appDir, &msg);
        logLine(msg);
    });

    QObject::connect(openBtn, &QPushButton::clicked, [&]() {
        if (!lastOutput.isEmpty() && QFileInfo::exists(lastOutput)) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(lastOutput));
        }
    });

    QObject::connect(helpBtn, &QPushButton::clicked, [&]() {
        QMessageBox::information(&win, "Aide — Fusion SRT",
            "FUSION SRT (Qt)\n"
            "- FFmpeg est téléchargé automatiquement dans ./lib au premier « Fusionner » ou via Paramètres -> « Install ffmpeg ».\n"
            "- Créer un raccourci dans les applis depuis l'onglet Paramètres.\n"
            "- Le bouton Ouvrir s'active une fois l'encodage terminé.");
    });

    QObject::connect(stopBtn, &QPushButton::clicked, [&]() {
        if (proc) { proc->kill(); logLine("Arrêt demandé…"); }
        if (installingFfmpeg) {
            cancelRequested = true;
            if (extractProc) extractProc->terminate();  // laisse le temps de fermer Firefox
            logLine("Annulation du téléchargement de FFmpeg…");
        }
    });

    QObject::connect(instBtn, &QPushButton::clicked, [&]() {
        startInstallFfmpegInternal(false);
    });

    QObject::connect(goBtn, &QPushButton::clicked, [&]() {
        startMergeInternal(false);
    });

    logLine(QFileInfo::exists(ffmpeg) ? "Prêt." : "ffmpeg absent dans ./lib : il sera téléchargé automatiquement au clic sur « Fusionner ».");
    if (argc > 1) videoEdit->setText(QString::fromLocal8Bit(argv[1]));
    refresh();
    win.show();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        if (extractProc) { extractProc->disconnect(); extractProc->terminate(); extractProc->waitForFinished(5000); }
    });
    return app.exec();
}
