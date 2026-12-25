# Estado (25 dic 2026)

- **Pi 4 real:** el monitor, el kernel de macOS 15.6.1 y el ramdisk arrancan. La prueba de gráficos (`dsptest=1`) se ve por HDMI a 1920x1080. LOG.TXT se guarda en el pendrive. Mouse y teclado todavía no funcionan: falta el driver USB para macOS.
- **macOS completo desde el disco (QEMU):** con 4 núcleos, macOS llega a la **pantalla de inicio de sesión completa** (fondo, hora, nombre y contraseña), dibujada por WindowServer con el compositor por software. Esto fue en QEMU con un Cortex-A76 (`PI4_CPU=cortex-a76-arm-cpu`), que tiene las instrucciones atómicas (LSE). Con el Cortex-A72 de la Pi, el mismo arranque es mucho más lento: el monitor emula unos 27 millones de atómicas una por una y, en 20 minutos, no pasa de la pantalla negra.
- **Arreglos de esta etapa:**
  - El monitor ahora maneja 4 núcleos: el timer de cada núcleo, un candado para el USB y el disco, y una tabla del kernel propia para cada núcleo que arranca.
  - Se borró el nodo `/vram` del device tree. Vacío, hacía esperar para siempre a IOSurface.
  - TCC responde "permitido" sin consultar a tccd, que al arrancar espera minutos a opendirectoryd.
  - SHA256 usa la versión NEON de corecrypto, en vez de instrucciones que el A72 no tiene.
  - AppKit ya no consulta a LaunchServices por la muesca de la pantalla.
  - Se emulan las instrucciones FMOV de media precisión (FP16).
  - Los errores no fatales del monitor ya no tapan la pantalla de macOS.
  - Los parches de `el2/emul.c` comparan más palabras: el de AppKit también se aplicaba en configd y mDNSResponder, que se caían sin parar.
- **Próximos pasos:**
  - Lograr el inicio de sesión automático con la cuenta `pi`. loginwindow lo intenta solo en su primer arranque, y WindowServer se cae una vez durante el arranque.
  - Que las atómicas no pasen por el monitor en el A72. En la Pi real, cada una cuesta mucho menos que en QEMU, así que puede que alcance tal como está.
  - Probar en la Pi real el pendrive con macOS completo. Ya se puede armar en un Mac con `bash build.sh --completo`
    (ver `docs/GUIA.md`); el camino del Mac todavía no se probó en un Mac de verdad.
- **GPU (`gpu/`):** hay un driver V3D probado contra un modelo, pero nunca corrió en hardware real. Para probarlo en la Pi, copiar `gpu/boot/gpu-test.img` al pendrive con el nombre `malum.img`.

Los archivos de Apple (kernelcache, sistema, caché dyld) nunca se suben a este repositorio: se generan en la máquina de cada uno con `build.sh`.

## 25/12: escritorio

En QEMU (Cortex-A76, 4 núcleos, disco ya usado una vez) el inicio de sesión automático del usuario `pi` llega al
escritorio: Finder, barra de menú y Dock, unos 25 minutos después de encender. El fondo sale amarillo liso (falta
ver por qué). WindowServer ya no se cae: nunca "aplana" ventanas con Metal (dos parches de SkyLight en el monitor).
