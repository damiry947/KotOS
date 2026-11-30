#!/bin/bash
set -e
ROOT="$HOME/kotos/rootfs"
QUEUE=/tmp/kotos_libqueue.txt
SEEN=/tmp/kotos_seen.txt
: > "$QUEUE"; : > "$SEEN"

add_lib() {
    local src="$1" dst="$ROOT$1"
    [ -e "$dst" ] && return 0
    [ -e "$src" ] || return 0
    grep -qxF "$src" "$SEEN" && return 0
    echo "$src" >> "$SEEN"
    mkdir -p "$(dirname "$dst")"
    cp -L "$src" "$dst"
    echo "$src" >> "$QUEUE"
}

copy_bin() {
    local src="$1"
    [ -e "$src" ] || { echo "нет $src"; return 0; }
    local dst="$ROOT$src"
    mkdir -p "$(dirname "$dst")"
    cp -L "$src" "$dst"
    chmod +x "$dst"
    echo "$src" >> "$QUEUE"
}

copy_tree() {
    local src="$1" dst="$ROOT$1"
    [ -d "$src" ] || { echo "нет каталога $src"; return 0; }
    mkdir -p "$(dirname "$dst")"
    cp -a "$src" "$dst"
}

for b in /usr/bin/Xorg /usr/bin/jwm /usr/bin/xterm /usr/bin/xkbcomp; do copy_bin "$b"; done

for d in /usr/lib/xorg/modules /usr/share/X11/xkb /usr/share/X11/xorg.conf.d \
         /usr/share/fonts/X11/misc /usr/share/fonts/truetype/dejavu \
         /etc/X11 /etc/fonts /etc/jwm; do copy_tree "$d"; done

# terminfo
for d in /lib/terminfo /usr/share/terminfo /etc/terminfo; do
    [ -d "$d" ] && copy_tree "$d"
done

# ld-linux по каноническому пути
add_lib /lib64/ld-linux-x86-64.so.2
add_lib /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2

i=1
while [ -s "$QUEUE" ]; do
    f=$(head -n "$i" "$QUEUE" | tail -n 1)
    if [ -z "$f" ]; then break; fi
    li=$(wc -l < "$QUEUE")
    [ "$i" -ge "$li" ] && break
    for lib in $(ldd "$f" 2>/dev/null | awk '{for(j=1;j<=NF;j++) if ($j ~ /^\//) print $j}'); do
        add_lib "$lib"
    done
    i=$((i+1))
done

# библиотеки самих модулей Xorg
find "$ROOT/usr/lib/xorg/modules" -name '*.so' | while read -r m; do
    for lib in $(ldd "$m" 2>/dev/null | awk '{for(j=1;j<=NF;j++) if ($j ~ /^\//) print $j}'); do
        add_lib "$lib"
    done
done

echo "файлов в rootfs: $(find "$ROOT" -type f | wc -l)"
du -sh "$ROOT"
