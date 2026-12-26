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

## macOS completo en un pendrive (solo en un Mac)

Esto arma el sistema completo, el que en QEMU llega a la pantalla de inicio de sesión. **En la Pi real todavía no se
probó**, y con el procesador de la Pi 4 es mucho más lento que en QEMU (ver `docs/ESTADO.md`). Hace falta:

- un Mac (con Apple Silicon o Intel) con macOS 13 o posterior y **40 GB libres**;
- un pendrive USB 3 de **32 GB o más** (se borra entero);
- una conexión a internet: descarga unos 15 GB de los servidores de Apple.

En la Terminal, dentro de la carpeta del proyecto:

```bash
bash build.sh --completo
```

1. Primero lista los pendrives conectados. Si hay más de uno, escribí el nombre del tuyo (por ejemplo `disk4`). Para
   confirmar, escribí `BORRAR`. Desde ahí ya no pregunta nada más, salvo la contraseña del Mac.
2. Descarga y descifra el sistema de Apple (15 GB; lo más largo). Si se corta, volvé a correr el mismo comando: sigue
   desde donde quedó.
3. Arma el disco de macOS (unos 10 minutos). Pide la contraseña del Mac: hace falta para montar los volúmenes del disco.
   Si macOS pregunta si «Terminal» puede acceder a un volumen o a un disco extraíble, tocá «Permitir».
4. Graba el pendrive y lo vuelve a leer para comprobarlo (unos 15 minutos con un pendrive USB 3).

En total tarda entre media hora y una hora y media. Cuando dice «Listo», el pendrive ya está expulsado: ponelo en un
puerto USB azul de la Pi 4, sin tarjeta SD, y enchufala. Usuario `pi`, contraseña `raspberry`; entra sola. Si al conectar
el pendrive a un Mac aparece «El disco que insertaste no es legible», tocá «Ignorar» (nunca «Inicializar»).

**Con Raspberry Pi Imager** en vez de grabarlo directamente: `bash build.sh --completo --imagen` deja
`build/malum-pi4-completo.img` (29 GB, cabe en un pendrive de 32 GB). Necesita 60 GB libres. Grabala con «Usar imagen
personalizada». También sirve `sudo dd if=build/malum-pi4-completo.img of=/dev/rdiskN bs=4m` (con `diskutil list`
para saber cuál es N), pero un error en N borra otro disco: el comando sin `--imagen` lo comprueba por vos.

Los archivos de Apple descifrados quedan en `downloads/sistema` (18 GB), para no descargarlos de nuevo la próxima vez.

**Actualizar un pendrive ya armado** (cuando cambia el monitor, el kernel o el driver de pantalla, no macOS): conectalo
al Mac (tocá «Ignorar» si dice que no puede leer un disco) y corré `bash build.sh --actualizar`. Arma los archivos de
arranque nuevos, los copia en el volumen MALUMPI4 y expulsa el pendrive. Tarda menos de un minuto y no borra nada.
Para liberar el espacio: `rm -rf downloads/sistema`. No compartas el pendrive grabado ni la imagen: tienen archivos de Apple.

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

ProjectMalum (Cam396, MIT, `LICENSE.malum` en la raíz): `xlate/appledt.py`, `xlate/nvram.py`, `xlate/fat32.py`,
`tools/macos_account.py` y muchas de las ideas.
Fuente font8x8 de Daniel Hepper (dominio público). El repositorio no incluye archivos de Apple: se descargan de Apple
al construir. No distribuyas la imagen resultante.
