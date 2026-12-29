#!/usr/bin/env bash
# Compile les deux versions autonomes : GTK (sans paquets -dev) et Qt (Qt5/Qt6 via pkg-config)
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"

# Génération de l'en-tête icon_png.h embarqué dans les binaires GTK et Qt
python3 - <<'PY'
data = open('icon.png', 'rb').read()
with open('icon_png.h', 'w') as f:
    f.write('#pragma once\n#include <stddef.h>\n')
    f.write('static const unsigned char icon_png[] = {%s,0};\n' % ','.join(map(str, data)))
    f.write('static const long icon_png_len = %d;\n' % len(data))
    f.write('#ifdef __cplusplus\n')
    f.write('static const unsigned char *APP_ICON_PNG = icon_png;\n')
    f.write('static const std::size_t APP_ICON_PNG_LEN = %d;\n' % len(data))
    f.write('#endif\n')
PY

# ---------- Version GTK ----------
L="/usr/lib/$(gcc -dumpmachine)"
LIBS="$L/libgtk-3.so.0 $L/libgobject-2.0.so.0 $L/libglib-2.0.so.0 -ldl"
FLAGS="-O2 -Wall -Wextra -no-pie -fno-pie -D_DEFAULT_SOURCE -s"
mkdir -p ../fusion-srt/lib
gcc $FLAGS -o ../fusion-srt/fusion-srt fusion-srt.c $LIBS
echo "Version GTK compilée : ../fusion-srt/fusion-srt"

# ---------- Version Qt (Qt5 ou Qt6) ----------
mkdir -p ../fusion-srt-qt/lib
if pkg-config --exists Qt6Widgets; then
    QT_PKGS="Qt6Widgets"
elif pkg-config --exists Qt5Widgets; then
    QT_PKGS="Qt5Widgets"
else
    echo "Erreur : Qt6Widgets ou Qt5Widgets introuvable (installez qt6-base-dev ou qtbase5-dev)." >&2
    exit 1
fi

QT_FLAGS="$(pkg-config --cflags --libs $QT_PKGS)"
g++ -O2 -std=c++17 -fPIC -o ../fusion-srt-qt/fusion-srt-qt fusion-srt-qt.cpp $QT_FLAGS
echo "Version Qt ($QT_PKGS) compilée : ../fusion-srt-qt/fusion-srt-qt"
