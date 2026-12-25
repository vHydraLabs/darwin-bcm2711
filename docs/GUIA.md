# malum-pi4: macOS 15.6.1 en una Raspberry Pi 4

Adaptación a la Raspberry Pi 4 (BCM2711, Cortex-A72) de la idea de
[ProjectMalum](https://github.com/Cam396/ProjectMalum), que arranca macOS 27 en la Raspberry Pi 5.

## Estado

**Todavía no hay escritorio.** Desde la v4, una Raspberry Pi 4 física (4 GB, revisión 1.5) arranca el kernel de macOS 15.6.1,
`launchd` y los programas del ramdisk de Apple, y llega hasta `enabling USB`, el mismo punto que en QEMU. La v5 añade el
logo, texto más pequeño y el registro guardado en el pendrive; de momento, eso solo se ha probado en QEMU.

| Parte | Estado |
|---|---|
| Kernel de macOS 15.6.1 (24G90) | Arranca en una Pi 4 real y en QEMU |
| `launchd` y programas de usuario del ramdisk de Apple | Funcionan en una Pi 4 real y en QEMU |
| Texto de arranque por HDMI | Funciona en una Pi 4 real |
| Registro guardado en `LOG.TXT` del pendrive | Funciona en QEMU con un puente PCIe simulado; sin probar en la placa |
| Imagen de SD | Funciona: una Pi 4 real arrancó desde un pendrive grabado con ella |
| USB, red y discos desde macOS | No hay drivers |
| Más de un núcleo | Sin probar: arranca con uno |
| Sistema completo: Finder, Safari, Ajustes, Terminal, Launchpad | No hecho. Falta el disco de macOS y los drivers |
| macOS aligerado | No hecho: necesita antes un escritorio que arranque |

El arranque termina en `restored_external`, el programa de restauración de Apple, que se queda esperando al USB.

## Crear la SD

Hace falta una Pi 4 de 2 GB o más, una SD de 1 GB o más y un Mac o un Linux con Python 3.9 o posterior y `curl`.

```bash
bash build.sh
```

En un Mac no hay que instalar nada más; si falta Python, macOS ofrece instalarlo (`xcode-select --install`).
En Debian/Ubuntu (o WSL) hace falta además `sudo apt install liblzfse1`.

Descarga unos 180 MB de los servidores de Apple y del repositorio de firmware de Raspberry Pi, y crea
`build/malum-pi4-sd.img`. Grábala con Raspberry Pi Imager («Usar imagen personalizada»). **Grabarla borra la SD.**

`prebuilt/` contiene el monitor y las piezas propias ya compiladas. Si están `aarch64-linux-gnu-gcc` y LLVM, se
compilan de nuevo; tras cambiar `el1/`, `el2/` o `xlate/patches.py`, ejecuta con `SAVE_PREBUILT=1` para actualizarlo.

## Qué deberías ver

Por HDMI, usa el puerto más cercano al USB-C. Tras el arranque del firmware y la carga de 342 MB sale
el logo y `[mon] malum-pi4 v7 monitor`, después `Darwin Kernel Version 24.6.0`. Unos segundos más tarde, la v7 muestra la
prueba de gráficos: barras de colores arriba, un fondo degradado azul y violeta, una ventana gris que cruza la pantalla y
un cursor. La dibuja el driver de pantalla nuevo, por el mismo camino que usará macOS, y se mueve hasta que apagas la Pi.
Cada minuto, `LOG.TXT` dice cuántos cuadros llegaron a la pantalla.
No es el escritorio de macOS. Para arrancar sin la prueba: `bash build.sh --cmdline "debug=0x14e serial=3 -v -noprogress keepsyms=1 rd=md0"`.
Por serie es lo mismo: 115200 baudios, GPIO 14 (TX), GPIO 15 (RX) y masa, a 3,3 V.

Cuando macOS lleva unos segundos callado, o falla, el monitor guarda todo lo mostrado en `LOG.TXT`, en el pendrive, y avisa con
`LOG SAVED`. Solo escribe dentro de ese archivo, que ya viene creado: si lo borras, copia otra vez `build/LOG.TXT`. Si no
puede guardarlo, repasa el registro en pantalla, página a página, para grabarlo en vídeo.
Si se para antes, las últimas líneas (una foto vale) dicen dónde. Las que empiezan por `[mon]` son del monitor.

## Cómo funciona

- `xlate/`: traduce el kernel de Apple para máquinas virtuales. El Cortex-A72 no tiene PAC, LSE ni criptografía:
  cada instrucción que falta se cambia por otra, por un bucle LL/SC o por una llamada al monitor.
- `el2/`: el monitor, en EL2. Copia las tablas de páginas de 16 KB de macOS a otras de 4 KB, que son las que admite
  este chip, y emula el GICv3, el reloj y las instrucciones restantes.
- `el1/`: código añadido al kernel. SHA-1 y AES por software, y `display.c`, la pantalla: crea el monitor que el kernel ya trae
  para máquinas virtuales (`AppleParavirtDisplay`) sin su GPU y copia con la CPU cada fotograma, y el cursor, a la salida HDMI.
  Con el argumento de arranque `dsptest=1` muestra una animación de prueba sin fin. El texto del monitor vuelve si macOS falla.
- `pack.py`: monta todo. `--run 60 --bundle` lo arranca en QEMU 10.1 en vez de crear la SD.
- `tools/`, `tests/`: depuración y pruebas. QEMU no simula cachés: `tools/icache_check.c` es un complemento suyo que avisa
  si se ejecuta código que un Cortex-A72 real podría no ver.

## Seguridad

Es un experimento, no un sistema para datos reales. `xlate/patches.py` desactiva la comprobación del disco raíz
firmado, la de arranque seguro y la de integridad del código criptográfico, y cifra con una clave fija y pública lo que
en un Mac cifra el Secure Enclave.

## Créditos y licencias

ProjectMalum (Cam396, MIT, `LICENSE.malum` en la raíz): `xlate/appledt.py`, `xlate/nvram.py`, `xlate/fat32.py` y muchas de las ideas.
Fuente font8x8 de Daniel Hepper (dominio público). El repositorio no incluye archivos de Apple: se descargan de Apple
al construir. No distribuyas la imagen resultante.
