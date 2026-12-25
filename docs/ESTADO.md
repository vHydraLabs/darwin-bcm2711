# Estado (25 dic 2026)

- **Pi 4 real:** el monitor, el kernel de macOS 15.6.1 y el ramdisk arrancan. La prueba de gráficos (`dsptest=1`) se ve por HDMI a 1920x1080. LOG.TXT se guarda en el pendrive. Mouse y teclado todavía no funcionan: falta el driver USB para macOS.
- **macOS completo desde el disco (QEMU raspi4b):** arrancan unos 80 procesos, entre ellos WindowServer, loginwindow, opendirectoryd y runningboardd. WindowServer usa el compositor por software (los parches de `el2/emul.c` se aplican), abre `external-0`, pone el modo 1280x720 y enciende la pantalla. **Todavía no manda ningún cuadro al driver:** no aparece ninguna línea `dsp: swap`.
- **Arreglado:** sin `bluetoothd`, WindowServer reintentaba conectarse sin parar (`com.apple.server.bluetooth.general.xpc`). Por eso `tools/light.py` ya no lo apaga.
- **Próximo paso:** ver dónde espera loginwindow (desenrollar sus hilos con gdb) y por qué no pide dibujar la pantalla de inicio.
- **GPU (`gpu/`):** hay un driver V3D probado contra un modelo, pero nunca corrió en hardware real. Para probarlo en la Pi, copiar `gpu/boot/gpu-test.img` al pendrive con el nombre `malum.img`.

Los archivos de Apple (kernelcache, sistema, caché dyld) nunca se suben a este repositorio: se generan en la máquina de cada uno con `build.sh`.
