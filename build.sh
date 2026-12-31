#!/bin/bash
# Descarga lo necesario y crea la imagen de SD en build/malum-pi4-sd.img. Funciona en macOS y en Linux.
# Solo necesita python3 (3.9 o posterior) y curl; en Linux, además, el paquete liblzfse1.
#
#   bash build.sh --completo           en un Mac: macOS completo en un pendrive de 32 GB o más (docs/GUIA.md)
#   bash build.sh --completo --imagen  lo mismo, pero en build/malum-pi4-completo.img, para grabar con Raspberry Pi Imager
#   bash build.sh --actualizar         en un Mac: pone el arranque nuevo en un pendrive ya armado (no borra macOS)
set -e; cd "$(dirname "$0")"
python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))' || { echo "Falta Python 3.9 o posterior. En un Mac: xcode-select --install"; exit 1; }
PY=$(command -v python3)

# gpu/: el plug-in de Metal para la GPU de la Pi (prebuilt/metal.tar.xz), y la lista de programas que macOS deja correr.
metal() {
    local D=downloads/sistema
    rm -rf $D/metal; mkdir -p $D/metal; tar -xJf prebuilt/metal.tar.xz -C $D/metal
    "$PY" tools/trust.py $D/merged.trustcache $D/system.trustcache $D/cryptex.trustcache $D/appos.trustcache downloads/ramdisk.trustcache \
        $D/metal/MalumV3DMetal.bundle/Contents/MacOS/MalumV3DMetal >/dev/null
}

completo() {
    local modo=pendrive disco tam lugar libre poco liviano= bajar=fetch D=downloads/sistema O=build/completo
    [ "$1" = --imagen ] && modo=imagen
    [ "$(uname)" = Darwin ] || { echo "El pendrive con macOS completo se arma en un Mac: usa las herramientas de disco de macOS."; exit 1; }
    cat <<EOF

== macOS 15.6.1 completo para la Raspberry Pi 4 ==
Descarga unos 15 GB de Apple, arma el disco y lo graba. Tarda entre media hora y una hora y media, según internet
y el pendrive. Necesita unos 40 GB libres en este Mac$([ $modo = imagen ] && echo " (60 GB con --imagen)"), o 26 GB si el sistema de
Apple se baja directo al disco sin guardarlo (lo elige solo cuando falta lugar).
Va a pedir la contraseña de este Mac (para armar el disco y para grabar el pendrive). Si macOS pregunta si Terminal
puede acceder a un volumen, decí que sí. No cierres esta ventana ni la tapa del Mac hasta que diga "Listo".

EOF
    rm -f $O/disco.img                                  # lo que dejó a medias una corrida que falló: se arma de cero
    lugar=$(df -k . | awk 'NR == 2 { print int($4 / 1048576) }')
    [ -f $D/system.img.ok ] && [ -f $D/cryptex.img.ok ] && libre=22 || libre=40
    [ $modo = imagen ] && libre=$((libre + 20))
    if [ "$lugar" -lt $libre ] && [ ! -f $D/system.img.ok ]; then
        # Poco lugar: el sistema de Apple (11,7 GB) va de la descarga directo al disco, sin guardarse en este Mac.
        poco=26; [ $modo = imagen ] && poco=46
        [ "$lugar" -ge $poco ] || { echo "Hay $lugar GB libres y hacen falta $poco GB (con todo: $libre GB). Liberá espacio y volvé a correr el mismo comando."; exit 1; }
        liviano=1; bajar=fetch-lean
        echo "Hay $lugar GB libres: alcanza bajando el sistema de Apple directo al disco, sin guardarlo. Si algo falla, la próxima vez se baja de nuevo."
    fi
    [ "$lugar" -ge $libre ] || [ -n "$liviano" ] || { echo "Hay $lugar GB libres y hacen falta $libre GB. Liberá espacio y volvé a correr el mismo comando."; exit 1; }
    caffeinate -i -w $$ &                               # que el Mac no se duerma mientras trabaja

    if [ $modo = pendrive ]; then
        echo "Conectá el pendrive (se va a borrar entero). Se elige ahora, así después podés dejar el Mac trabajando solo."
        disco=$("$PY" tools/stick.py choose) || exit 1
        tam=$("$PY" tools/stick.py size "$disco")
    fi

    echo; echo "== 1/4: Descargando el sistema de los servidores de Apple (unos 15 GB; si se corta, volvé a correr el comando) =="
    "$PY" tools/disk.py $bajar $D
    metal

    echo; echo "== 2/4: Armando los archivos de arranque =="
    "$PY" pack.py --kc downloads/kernel_raw.img --dt downloads/dt.bin --trustcache $D/merged.trustcache --firmware downloads \
        --disk "$("$PY" tools/disk.py uuid)" --cpus 4 --cmdline "debug=0x14e serial=3 -v -noprogress keepsyms=1" --out $O --sd $O/arranque.img >/dev/null

    echo; echo "== 3/4: Armando el disco de macOS (unos 10 minutos; ahora pide la contraseña del Mac) =="
    if [ $modo = pendrive ]; then espacio=$("$PY" tools/stick.py room $O/arranque.img "$disco"); else espacio=29000000000; fi   # cabe en un pendrive de 32 GB
    sudo MALUM_OFF="$MALUM_OFF" "$PY" tools/disk.py image $D $O/disco.img $espacio

    echo; echo "== 4/4: Grabando =="
    if [ $modo = pendrive ]; then
        sudo "$PY" tools/stick.py write $O/arranque.img $O/disco.img "$disco" "$tam"
        rm -f $O/disco.img
        cat <<EOF

Listo: el pendrive tiene macOS completo. Ponelo en un puerto USB azul de la Pi 4 (sin tarjeta SD) y encendela.
Usuario: pi   Contraseña: raspberry   (entra sola). El primer arranque tarda mucho: dale al menos 30 minutos.
Si macOS dice que no puede leer el pendrive al conectarlo a este Mac, tocá "Ignorar": no lo inicialices.
Para liberar 18 GB en este Mac: rm -rf $PWD/$D  (si lo borrás, la próxima vez descarga todo de nuevo).
EOF
    else
        "$PY" tools/stick.py file $O/arranque.img $O/disco.img build/malum-pi4-completo.img
        rm -f $O/disco.img
        cat <<EOF

Listo: $PWD/build/malum-pi4-completo.img (29 GB). Grabala en un pendrive de 32 GB o más con Raspberry Pi Imager
(«Usar imagen personalizada»). Usuario: pi   Contraseña: raspberry. No compartas la imagen: tiene archivos de Apple.
EOF
    fi
}

# Un pendrive ya armado con --completo: solo cambian los archivos de arranque (monitor, kernel y driver de pantalla).
# macOS, el usuario y lo que ya hizo el primer arranque quedan como están.
actualizar() {
    local D=downloads/sistema O=build/completo V=/Volumes/MALUMPI4
    [ -f $D/merged.trustcache ] || { echo "Primero hace falta haber corrido una vez: bash build.sh --completo"; exit 1; }
    [ -d $V ] || { echo "Conectá el pendrive de la Pi a este Mac (si dice que no puede leer un disco, tocá «Ignorar») y volvé a correr el comando."; exit 1; }
    echo "Armando los archivos de arranque nuevos..."
    metal
    "$PY" pack.py --kc downloads/kernel_raw.img --dt downloads/dt.bin --trustcache $D/merged.trustcache --firmware downloads \
        --disk "$("$PY" tools/disk.py uuid)" --cpus 4 --cmdline "debug=0x14e serial=3 -v -noprogress keepsyms=1" --out $O --sd $O/arranque.img >/dev/null
    cp $O/monitor.img $V/malum.img; cp $O/macos15.bin $V/macos15.bin; cp $O/config.txt $V/config.txt; sync
    diskutil eject $V >/dev/null && echo "Listo: el pendrive tiene el arranque nuevo. Ya podés sacarlo y ponerlo en la Pi." \
        || echo "Listo. Expulsá el pendrive desde el Finder antes de sacarlo."
}

python3 tools/fetch.py downloads
if [ "$1" = --completo ]; then shift; completo "$@"; exit; fi
if [ "$1" = --actualizar ]; then actualizar; exit; fi
python3 pack.py --kc downloads/kernel_raw.img --dt downloads/dt.bin --ramdisk downloads/ramdisk.bin --trustcache downloads/ramdisk.trustcache \
    --firmware downloads --sd build/malum-pi4-sd.img "$@"
echo; echo "Lista: $PWD/build/malum-pi4-sd.img"
