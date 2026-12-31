# Estado (25 dic 2026)

- **Pi 4 real:** el monitor, el kernel de macOS 15.6.1 y el ramdisk arrancan. La prueba de gráficos (`dsptest=1`) se ve por HDMI a 1920x1080. LOG.TXT se guarda en el pendrive. Mouse y teclado: ver abajo ("teclado y mouse"); en la Pi real todavía no se probaron.
- **macOS completo desde el disco (QEMU):** con 4 núcleos, macOS llega a la **pantalla de inicio de sesión completa** (fondo, hora, nombre y contraseña), dibujada por WindowServer con el compositor por software. Esto fue en QEMU con un Cortex-A76 (`PI4_CPU=cortex-a76-arm-cpu`), que tiene las instrucciones atómicas (LSE). Con el Cortex-A72 de la Pi, el mismo arranque es mucho más lento: el monitor emula unos 27 millones de atómicas una por una y, en 20 minutos, no pasa de la pantalla negra.
- **Atómicas en el A72:** la primera vez que una atómica LSE (CAS, SWP, LDADD...) o un LDAPUR/STLUR de la caché compartida de dyld pasa por el monitor, el monitor la reemplaza por un salto a una versión ARMv8.0 (LDXR/STXR) en una página propia, mapeada en todos los programas que usan esa caché (`el2/tramp.c`, `el2/lse.c`). Cada sitio pasa por el monitor una vez en lugar de millones: en 20 minutos de arranque en QEMU con el A72, unas 4500 atómicas emuladas (930 trampolines) contra 5,2 millones antes. Con la máquina menos cargada, WindowServer dibujó su primer cuadro a los 5 minutos (antes no llegaba en 20). La lista de páginas libres de la caché (`el2/cachegaps.h`) sale de `tools/cachegaps.py` y sirve solo para la caché de 24G90.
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
  - Las instrucciones AES de corecrypto (`ccaes_arm_encrypt_cbc` y otras) son ahora lo que más pasa por el monitor en el A72.
  - Probar en la Pi real el pendrive con macOS completo. Ya se puede armar en un Mac con `bash build.sh --completo`
    (ver `docs/GUIA.md`); el camino del Mac todavía no se probó en un Mac de verdad.
- **GPU (`gpu/`):** hay un driver V3D probado contra un modelo, pero nunca corrió en hardware real. Para probarlo en la Pi, copiar `gpu/boot/gpu-test.img` al pendrive con el nombre `malum.img`.

Los archivos de Apple (kernelcache, sistema, caché dyld) nunca se suben a este repositorio: se generan en la máquina de cada uno con `build.sh`.

## 25/12: escritorio

En QEMU (Cortex-A76, 4 núcleos, disco ya usado una vez) el inicio de sesión automático del usuario `pi` llega al
escritorio: Finder, barra de menú y Dock, unos 25 minutos después de encender. El fondo sale amarillo liso (falta
ver por qué). WindowServer ya no se cae: nunca "aplana" ventanas con Metal (dos parches de SkyLight en el monitor).

## 25/12: teclado y mouse

macOS no tiene driver para el USB de la Pi, pero sí para el teclado y el mouse "virtio" de las máquinas virtuales de
Apple (AppleVirtIOInput). El monitor ahora busca teclados y mouses USB (en todos los puertos y hubs, también detrás
del hub USB 2 de la Pi), los lee unas 100 veces por segundo y se los pasa a macOS como dos dispositivos virtio más,
en el mismo bus PCIe virtual que el disco. Las luces del teclado (mayúsculas) vuelven al teclado.

- Probado en QEMU: el monitor recibe las teclas y el mouse (`tests/usb_hid.sh`), y el driver de macOS las toma y
  pide más. Todavía falta verlo en la pantalla (escribir en el login, mover el puntero): en las pruebas, la pantalla
  quedó negra después del login.
- Un driver de DriverKit (AppleUserHIDEventDriver) quiso tomar uno de los dos y nunca arrancó ("user server
  timeout"), igual que IOUserDockChannelSerial en todos los arranques. Si macOS no usa el driver del kernel en su
  lugar, las teclas no llegan a las aplicaciones: es lo próximo que hay que mirar.
- Se agregaron tres teclas que faltaban en la tabla de Apple: la tecla ISO (`<>`, al lado de shift izquierdo),
  imprimir pantalla y suprimir.
- Falta: enchufar teclado o mouse con macOS ya andando (hoy tienen que estar conectados al encender).

## 25/12: el procesador de la Pi (Cortex-A72)

Probado en QEMU con el mismo procesador que la Pi 4 (antes las pruebas usaban un A76, que tiene más instrucciones):

- loginwindow y otros procesos se caían con "instrucción no definida": Apple usa aritmética de media precisión
  (FP16), que el A72 no tiene. El monitor ahora la hace: operaciones, comparaciones, conversiones y las versiones
  vectoriales, pasando por precisión simple (da el mismo resultado). Con esto no se cae más ninguno.
- AES: corecrypto usa las instrucciones AES de Apple, que el A72 no tiene, y el monitor las hacía una por una
  (más de 10 millones de veces por arranque). Ahora corecrypto elige su AES por software (Gladman para CBC,
  LibTomCrypt para ECB). Las funciones de ECB están en páginas que nunca paran en el monitor: se parchean desde la
  primera trampa de AES, que dice dónde está cargada la biblioteca compartida.
- El informe "quiet for 25 s" lista ahora las instrucciones que más paran en el monitor (`[mon] hot`), para saber
  qué arreglar después.
- En QEMU el A72 es mucho más lento que el A76: a los 25 minutos ya corren WindowServer, Dock, Finder y el fondo,
  y en la pantalla se ve el cursor.

## 26/12: primer arranque en la Pi real

macOS completo arrancó desde el pendrive en la Pi 4: el texto y el logo se ven bien, llegan WindowServer, Finder y
loginwindow. Dos problemas del LOG.TXT, arreglados sin probar todavía en la placa:

- Al tomar macOS la pantalla, rayas de colores en toda la pantalla. macOS escribe la imagen sin pasar por la caché y
  el driver la leía a través de ella: en la Pi leía datos viejos de a 64 bytes (16 píxeles). QEMU no tiene caché, por
  eso ahí nunca pasó. El driver ahora descarta su copia en caché antes de copiar cada fila.
- macOS mataba Finder (41 veces), loginwindow y WindowServer con "CODE SIGNING: rejecting invalid page": el monitor
  cambia páginas de código para el A72 y macOS, al revisarlas otra vez, las da por corruptas. `cs_invalid_page` ahora
  deja usar la página y no mata a nadie (parche de kernel en `xlate/patches.py`).
- En la Pi, lo que más para en el monitor es PMULL (GCM, cifrado): unos 36 millones de veces. Próximo a arreglar.

## 26/12 (noche): logo con barra en la Pi, sin rayas

- En la Pi se ve el logo de Apple con la barra de carga, limpio: el arreglo de las rayas funcionó.
- Si el monitor está en la salida HDMI 1, solo se ve el cuadro de colores de la Pi: la imagen sale por la HDMI 0
  (la que está al lado de la entrada de corriente).
- El LOG.TXT ahora dice cada minuto cuántas imágenes llegan a la pantalla (`dsp: last minute`) y, cada 2 minutos, en
  qué se va el tiempo (`[mon] time`): código de usuario, kernel, esperando, y lo que cuesta cada motivo de parada en el
  monitor (`[mon] monitor`), con las páginas de código más ocupadas.
- En QEMU, lo que más tiempo se comía eran los fallos de página de las tablas en sombra (más de la mitad del tiempo
  de los 4 núcleos en algunos tramos). Cada fallo ahora lee de una vez la tabla de macOS de esos 2 MiB en lugar de
  recorrerla 128 veces, solo limpia la caché de las páginas de código que se van a usar, y solo invalida esas líneas
  de la caché de instrucciones (antes la de todos los núcleos entera). Cada fallo cuesta casi 3 veces menos.
- Disco: los pedazos seguidos de un mismo pedido van al pendrive en un solo comando USB (hasta 64 KiB).
- LDRAA se cambia por LDR la primera vez que para, y AES-ECB y la preparación de claves AES-256 de corecrypto se hacen
  enteras en el monitor (una parada por llamada en lugar de 28 por bloque).
- Las tablas en sombra de la región compartida (la caché de bibliotecas de dyld) son ahora las mismas para todos los
  programas: XNU les pone a todos las mismas tablas, así que una página que un programa ya hizo entrar está para el
  siguiente. Antes de volver a usar una de esas tablas se compara con la tabla de macOS, y si macOS le dio a un
  programa su propia tabla ahí ("unnest"), ese programa deja de usar la compartida. En QEMU los fallos de código de
  programas bajaron de unos 590.000 a 95.000 cada 2 minutos.
- El informe de cada 2 minutos cuenta también los fallos por tipo, los TLBI por tipo y las instrucciones de kernel
  que más se emulan (lo primero: leer SCTLR_EL1, unas 6.000 veces por segundo).
- Atómicas: unas 400.000 por arranque no se podían reemplazar porque no había lugar para su trampolín a menos de
  128 MiB (entre ellas la del rasterizador por software de QuartzCore, que dibuja la pantalla). Ahora los trampolines
  van también en los tramos de ceros al final del código de cada biblioteca de la caché (`cache_tail` en
  `el2/cachegaps.h`, de `tools/cachegaps.py`), y si macOS vuelve a leer esa página del disco, se escriben de nuevo.
  En QEMU ya no queda ninguna sin lugar.
- SHA1, AES-CTR y AES-CBC (cifrar) de corecrypto se hacen enteros en el monitor, una parada por llamada (o por cada
  1024 bloques). Las paradas por criptografía bajaron unas 22 veces.
- La pantalla de macOS es ahora de 1280x720 también en la Pi, y la placa de video la agranda al monitor: macOS dibuja
  cada cuadro con el procesador, y así son 2,25 veces menos píxeles que en 1920x1080. (Después: 1152x648, ver 26/12
  noche, segunda parte.)

## 27/12: más memoria para macOS

- El LOG de una noche entera en la Pi: macOS llegó a la sesión (puntero y una notificación), pero sin fondo, Dock ni
  barra de menú. En un momento cerró de una vez 49 programas inactivos por falta de memoria (jetsam). Tenía 1 GB.
- Ahora macOS tiene 2 GB (de 0x40000000 a 0xC0000000, `--ram-top 0xC0000000` por defecto): la Pi tiene que ser de
  4 GB o más. En una de 2 GB el monitor lo dice en pantalla y se para (para esa: `--ram-top 0x80000000`). Más arriba
  de 0xC0000000 está el PCIe virtual: para darle más habría que moverlo.
- Probado en QEMU con un modelo de Pi 4 de 4 GB: arranca igual y no mata ningún programa (antes, 35 en el mismo tramo).
- DumpPanic ya no se cierra cada 2 minutos: pack.py saca /product/util del device tree (como el proyecto original).
- Con 2 GB, QEMU llega a 68–70 cuadros por minuto a los 17 minutos, sin ningún programa cerrado. El informe del monitor
  dice también cuántas tablas de la reserva usa (pool-tables) y si se llenó (pool-resets).

## 27/12: qué hace macOS en la pantalla negra

- El monitor anota en el LOG, cada 2 minutos, la lista de procesos de macOS (`[mon] ps`) y cuánto procesador usó cada
  uno (`[mon] busy processes nombre=usuario+kernel`, en muestras de 1/100 s por núcleo).
- En QEMU, con la pantalla negra después del login, corren WindowServer, Dock, Finder, WallpaperAgent, SystemUIServer y
  ControlCenter, pero el procesador está al 100 %: lsd (la base de datos de aplicaciones) se lleva casi un cuarto, y
  después XProtect, ReportCrash, trustd, syspolicyd y coresymbolicationd. lsd además se cae al guardar su base de
  datos (abort en `_LSDatabaseSave`), y en el arranque siguiente la arma de nuevo.
- tools/disk.py borra las aplicaciones de Apple salvo Ajustes, Launchpad y Terminal (Finder y Safari no están en
  /System/Applications): menos trabajo para lsd. tools/light.py apaga además ReportCrash, spindump,
  coresymbolicationd, osanalyticshelper, los escaneos de XProtect y más agentes de la cuenta de Apple (akd y
  appleaccountd quedan: Ajustes los usa). Esto cambia el disco: hace falta `bash build.sh --completo` (usa lo ya
  descargado). No está probado en QEMU, que usa un disco armado en Linux.

## 26/12 (tarde): menos paradas en el monitor y mediciones

- **crc32 de libz**: usaba PMULL, que el Cortex-A72 no tiene; el monitor lo emulaba instrucción por instrucción, unas
  8 paradas cada 64 bytes. Mientras lsd guardaba y revisaba su base de datos eran hasta 12 millones de paradas en 2
  minutos (un tercio del tiempo del monitor). Ahora el monitor corre la función entera con la instrucción CRC32X de la
  Pi (mismo resultado, comprobado contra una simulación del código de Apple). Paradas por cripto a los 10 minutos:
  920 mil antes, 62 mil ahora.
- **Trampolines en las colas de páginas de código de Apple**: apagados. La página es la del archivo: cuando macOS la
  volvía a leer del disco el trampolín desaparecía, y WindowServer se cayó justo en uno (prueba de 1 GB).
- **SCTLR_EL1**: cada excepción desde un programa lo leía (una parada, unas 5000 por segundo) para prender la
  autenticación de punteros, que el A72 no tiene. Ya no.
- **LOG.TXT** ahora tiene `[mon] boot seconds` (segundos desde que se prende hasta launchd, WindowServer,
  loginwindow, Dock, Finder, WallpaperAgent, SystemUIServer y ControlCenter), `[mon] busy process N` (algunas
  direcciones de los 3 procesos que más usan) y, por minuto, `dsp: last minute: N frames, M changed, copy X us`
  (cuadros, cuántos cambiaron algún píxel de verdad y cuánto tarda copiar cada uno).
- Medido en QEMU (no en la Pi): primer arranque con disco limpio, Dock y Finder a los 1440 s; arranques siguientes
  sobre el mismo disco, a los 570–680 s. Copiar un cuadro: 11–20 ms en QEMU. El escritorio se ve (Dock, barra de
  menú, Finder); el fondo es amarillo porque el disco de QEMU no tiene el arreglo de tools/light.py.
- **lsd** sigue siendo lo que más tarda: en cada arranque arma de nuevo su base de datos
  (`rebuildDatabaseContentForFrameworkAtURL`, `_LSHoistLibraryItems`) y los demás programas esperan su candado
  (`syncRead`). Ya no se cae al guardarla. En un arranque no pasó por la carga de una base guardada
  (CSStore2::Store::_Create): no encuentra una. En QEMU macOS avisa "Your disk is almost full" y APFS pide liberar
  13 GB que no encuentra: el disco de prueba de QEMU es de 20,5 GB. Con poco espacio macOS borra cachés, y la base de
  lsd podría ser una de ellas. En la Pi el disco ocupa el pendrive entero (256 GB): ahí no debería pasar. Falta
  confirmarlo con el LOG.TXT de la Pi (`[mon] boot seconds` del segundo arranque y si lsd sigue arriba en
  `[mon] busy processes`).

## 26/12 (noche): la GPU de la Pi conectada a macOS, y cuadros copiados aparte

- **Driver de la GPU (V3D) dentro de macOS.** El driver de ProjectMalum, adaptado a la GPU de la Pi 4, ahora arranca
  con el kernel (detalles en `gpu/README.md`, sección "In macOS"). El monitor le da a macOS la memoria, la interrupción y el reloj de la GPU.
  El plug-in de Metal se instala en el disco con `build.sh --completo`.
  - En QEMU no hay GPU: el registro dice `[gpu] V3D not found: drawing stays on the CPU` y macOS sigue como antes.
  - **En la Pi nunca se probó.** Lo que diga `LOG.TXT` en la línea `[gpu]` es lo primero a mirar. Si macOS se cuelga por esto,
    armar con `GPU=0 bash build.sh --completo` lo deja afuera.
- **Copia de cada cuadro en un hilo aparte** (`el1/display.c`): WindowServer ya no espera la copia para seguir dibujando.
  En QEMU, en el mejor minuto con el escritorio: 155 cuadros (141 distintos), contra 95 como máximo antes; copia promedio 6,8 ms.
  QEMU no sirve para medir los cuadros por segundo de la Pi.

## 26/12 (noche, segunda parte): la fecha de macOS y una pantalla un poco más chica

- **macOS arrancaba muchas veces con fecha 1 de enero de 1970** (también en la Pi: `LOG-noche.txt` y `LOG-arcoiris.txt`).
  En el árbol de dispositivos había dos relojes, `pl031-rtc` y `avp-rtc`, y el primero en arrancar le da la hora a
  macOS. `avp-rtc` lee un registro que nadie atiende y da casi 0. `pack.py` ahora saca `avp-rtc`.
  - Visto en QEMU con gdb: el kernel recibía 0 en `clock_initialize_calendar` cuando ganaba `avp-rtc`. Sin el nodo,
    `launchd` muestra la fecha real y no aparece más `Failed to read AvpRtc NVRAM variable`.
  - Con fecha 1970 todos los archivos nuevos quedaban más viejos que los del sistema (2025). Es la causa más probable de
    que lsd vuelva a registrar las apps en cada arranque (ver abajo cuando se confirme).
- **Pantalla de macOS 1152x648** (antes 1280x720): 2,8 veces menos píxeles que 1080p (antes 2,25). La placa de video
  la sigue agrandando al monitor. Probado en QEMU: el escritorio se ve bien.
- **Sin bloqueo por inactividad.** Con la fecha bien, en QEMU la sesión se abrió en la pantalla de bloqueo pidiendo
  contraseña: el escritorio tardó más que los 20 minutos de inactividad de macOS. `tools/macos_account.py`
  (`never_idle`) ahora pone `idleTime` 0 en `com.apple.screensaver` (sistema y usuario), `askForPassword` 0 para el
  usuario, y los temporizadores de reposo en 0. Probado sobre un disco falso. En QEMU no alcanzó: ver "abrir
  aplicaciones en QEMU", más abajo.
- **lsd**, lo que se sabe: el lsd de root vuelve a "sembrar" la base en cada arranque (`Seeding database with UID: 0`),
  pero eso tarda 1 minuto. Dos veces la base guardada tenía mal el checksum (`kCSStoreBadChecksumErr`), seguramente
  por apagar sin cerrar macOS. Lo que sigue ocupado 15 minutos o más es otro lsd, y sus mensajes se pierden porque
  macOS no llega a guardarlos antes de que se corte. Sin resolver todavía.
- **La hora no vuelve atrás entre arranques.** La Pi no tiene reloj con pila: cada arranque empezaba en la hora en que
  se armó la imagen. Ahora el monitor escribe la hora en la primera línea de `LOG.TXT` cada vez que guarda el log
  (`malum-pi4 log 1798318446`) y al arrancar sigue desde ahí. En QEMU: el segundo arranque empezó en 22:07 en vez de
  22:01, con `[usb] clock starts from the last save in LOG.TXT` en el log. `tests/usb_virt.sh` pasa.

## 27/12: abrir aplicaciones en QEMU

- **La sesión ya no arranca bloqueada.** `never_idle` no alcanzaba: con esos ajustes puestos, la sesión de QEMU seguía
  apareciendo con la pantalla de bloqueo. La causa: macOS anota en `/Library/Preferences/com.apple.loginwindow.plist`
  `autoLoginUserScreenLocked = true` cuando la pantalla se bloquea, y en el arranque siguiente el login automático
  abre la sesión ya bloqueada. Como la Pi se apaga desenchufándola, eso quedaba para siempre.
  `tools/macos_account.py` ahora lo deja en `false`. Probado en QEMU poniéndolo en `false` en el disco de prueba: el
  escritorio llegó a los 570 s sin pedir contraseña. powerd mueve el archivo de reposo a
  `/Library/Preferences/com.apple.PowerManagement.plist` y deja ahí los temporizadores en 0 (visto en ese disco).
- **biometrickitd queda encendido** (`tools/light.py`). Sin él, coreauthd ocupa un núcleo minutos enteros esperando a
  BiometricKit cada vez que la pantalla de bloqueo pide la contraseña. Con él encendido, coreauthd no aparece entre
  los procesos ocupados y el Dock llegó antes (517 s contra 570–600 s).
- **Probado con el mouse:** el menú Apple abre; "Acerca de esta Mac" abre en ~90 s (macOS 15.6.1, 1,98 GB);
  "Más información…" abre Ajustes del Sistema en ~4 min la primera vez, con la pantalla "Pi HDMI Display 1152x648".
  El Centro de notificaciones abre con sus widgets.
- **El teclado no llegaba a las aplicaciones** (resuelto el 28/12, ver abajo). El monitor entregaba todas las teclas
  (en QEMU, 122 de 122: `nkeys`, `khead` y `ktail` del monitor) y el driver de macOS las tomaba, pero ninguna
  aplicación las recibía.
- En el disco de prueba de QEMU están todas las aplicaciones de Apple, y sus widgets (Bolsa, Calendario, Podcasts,
  Fotos, Casa…) se llevan casi todo el procesador al abrir "Escritorio y Dock". El disco de `--completo` borra esas
  aplicaciones, y sus widgets van dentro de ellas.
- macOS ve 1,98 GB: es el límite de 2 GB de arriba (por encima de 0xC0000000 está el PCIe virtual).

## 28/12: armar el pendrive con poco lugar en el Mac

- `build.sh --completo` pedía 40 GB: guardaba a la vez la descarga cifrada, el sistema descifrado (11,7 GB), el
  cryptex y la imagen del disco. Ahora, si no alcanzan y el sistema no está ya bajado, pide 26 GB (46 con `--imagen`):
  el sistema de Apple va de la descarga, descifrado por `aea` en el camino, directo a la imagen del disco, sin
  guardarse (`disk.py fetch-lean` y `disk.py image`). Su SHA-256 se comprueba mientras se copia; si la descarga se
  corta, hay que volver a correr el comando y se baja de nuevo. El cryptex, si no entran la copia cifrada y la
  descifrada, también se descifra mientras baja.
- Probado en Linux: la clave de `aea` sale de los primeros 64 KiB pedidos por rango a Apple, y la imagen se arma bien
  desde un flujo (y se detiene si el flujo llega corto). Falta probarlo en un Mac: que `aea decrypt` lea de un pipe.

## 28/12: el teclado anda

- La causa: el driver de teclados de Apple (la personalidad "HID Keyboard Driver" del dext AppleUserHIDDrivers) sólo
  toma interfaces HID que tienen la propiedad `HIDDefaultBehavior`, que ponen las personalidades USB de Apple y no la
  del teclado virtio. La interfaz del teclado quedaba sin driver (visto con `ioreg` y `hidutil list` desde un servicio
  de prueba en el disco de QEMU). El mouse sí anda porque lo toma la personalidad genérica, que no la pide.
- Arreglo: `xlate/xlate.py` (`keyboard_driver`) cambia, en la lista de drivers del kernel, la clave
  `IOPersonalityPublisher` de la personalidad AppleVirtIOInputKeyboard por `HIDDefaultBehavior = ""`, con el mismo
  largo. Se aplica al armar el arranque (`build.sh`, también `--actualizar`).
- Probado en QEMU: el log muestra `AppleVirtIOInputKeyboard ... open by AppleUserHIDEventDriver`. Cmd+Q cierra Ajustes,
  Cmd+Espacio abre Spotlight y se escribe en él, Cmd+Shift+U abre Utilidades en Finder, escribir "term" elige Terminal
  y Cmd+O lo abre.
- Spotlight no encuentra aplicaciones: la versión liviana apaga su índice (`metadata.mds`). Para abrir apps: Launchpad,
  el Dock o Finder.
- Una prueba que no era la causa: con `IOMatchDefer` el teclado se creó después de kernelmanagerd y siguió sin driver.

## 28/12: a dónde se va el arranque (QEMU)

- Con el teclado andando, desde la Terminal de macOS se leyó `log show` del arranque. Hasta el escritorio:
  loginwindow arranca a los ~60 s; el inicio de sesión automático tarda ~100 s (SecurityAgent abre su ayudante
  SecurityAgentHelper, una aplicación, y eso solo lleva ~50 s; verificar la contraseña ~14 s); abrir Dock, Finder y la
  barra de menús ~85 s. Todo el tiempo los 4 núcleos están ocupados: no hay una espera fija que sacar, es trabajo.
- kernelmanagerd tarda ~2 min en validar los drivers (dexts): el volumen del sistema no está "sellado" para el kernel
  (`openat_authenticated_np` falla con error 80) y valida la firma de cada uno. Por eso el mouse y el teclado andan
  recién ~2 min después de que arranca. Va en paralelo con el resto.
- QEMU es muy lento para medir: un bucle de bash tarda 27,6 s en macOS en QEMU y 0,37 s nativo en la misma máquina
  (75 veces). La Pi 4 es unas 4-5 veces más lenta que esa máquina en nativo, así que los tiempos de QEMU exageran
  mucho; el número real sale del LOG.TXT de la Pi (`[mon] boot seconds`).
- Apagados además (tools/light.py): mobileassetd y thermalmonitord (siempre activos, KeepAlive), thermald y los
  servicios de cámaras (cmio). En QEMU el Dock apareció a los 320 s en vez de 350 s; escritorio, Finder y Terminal
  bien.

## 28/12: el fondo de pantalla aparece

- La causa del fondo amarillo (el "fondo de error" de macOS): el código Swift de macOS pasa de nanosegundos a ticks del
  reloj del procesador como si ese reloj fuera de 24 MHz, como en los chips de Apple (en `swift_task_enqueueGlobalWithDeadline`
  la cuenta 3/125 está fija), sin mirar el device tree. El de la Pi iba a 54 MHz: cada espera de Swift (`Task.sleep`,
  los "watchdogs" de WallpaperAgent) vencía al instante. WallpaperAgent descartaba la imagen ya dibujada por "tiempo
  agotado" (WallpaperExtensionError 3 = `timedout`) y caía al video (que no hay) y de ahí al fondo amarillo.
- Arreglo: el monitor pone el contador de la Pi a 24 MHz antes de arrancar macOS (`el2/board.c`, `timer_24mhz`): el
  contador sale del cristal de 54 MHz por un divisor (registro 0xff800008, el firmware lo deja en 1:1); 2^31·24/54 lo
  deja en 24 MHz. Después mide la velocidad real contra el timer de 1 MHz y la usa para sus propias cuentas; el LOG.TXT
  la muestra en `hz=` (0x16e3600 = 24 MHz). El device tree dice 24 MHz (`pack.py --freq`). En la Pi, el registro
  `CNTFRQ_EL0` sigue diciendo 54 MHz (sólo lo puede cambiar el firmware); macOS usa el device tree.
- También: el reloj virtual de macOS empieza en 0 cuando arranca el monitor (`el2/gic.c`, `cntvoff`), como después de
  iBoot.
- `tools/light.py` escribe el `Index.plist` del fondo con la forma que usa macOS 15 (la imagen en `Files`, relleno y
  color de fondo), copiada de lo que escribe el propio macOS al elegir una imagen.
- Probado en QEMU: los watchdogs ya no vencen al instante y la imagen se crea. En QEMU (75 veces más lento) el primer
  arranque tarda más de un minuto en dibujar la imagen de 3840x2160 y macOS lo corta; desde el segundo arranque usa la
  copia chica guardada y el fondo aparece (captura del escritorio con el bosque). En la Pi debería salir desde el primero.
- Falta ver en la Pi: que el LOG.TXT diga `hz=0x16e3600` (si dice otra cosa, el divisor no tomó).

## 29/12: medir los cuadros por segundo en la Pi

- El LOG.TXT tiene ahora, cada minuto, `dsp: fps average X.Y best second N`: cuadros que cambiaron la pantalla por
  segundo, en promedio y en el mejor segundo del minuto. macOS sólo dibuja cuando algo cambia (mover una ventana,
  abrir Launchpad): para medir hay que mover cosas durante un minuto. El puntero no cuenta: se dibuja aparte.
- El tiempo de copia (`copy ... us`) se calculaba con el contador a 54 MHz; ahora usa 24 MHz.
- El tope de la pantalla es ~60 cuadros (un cuadro cada 16 ms). Lo que limita es el procesador: WindowServer dibuja
  todo con la CPU (sin GPU) y el monitor se lleva parte (en QEMU ~23 %: tablas de páginas, porque el A72 no tiene las
  páginas de 16 KB de macOS). La GPU (V3D) está conectada pero nunca se probó en la Pi.
- En QEMU (que no sirve para medir la Pi): 0,5-1 cuadros por segundo de promedio, 6-10 en el mejor segundo.
- En QEMU el fondo a veces sale amarillo: el primer dibujo de la imagen tarda más de un minuto y macOS lo corta. En la
  Pi, unas 15 veces más rápida que QEMU, no debería pasar.

## 30/12: primera prueba con la GPU en la Pi, y el USB

- LOG de la Pi: reloj a 24 MHz (`hz=0x16e3600`), **la GPU arrancó dentro de macOS** (`[gpu] V3D online,
  MalumV3DAccelerator published`; copia 1024x768 a ~5300 MB/s, cálculo 30,9 GFLOPS). launchd a los 6 s, WindowServer y
  loginwindow a los 61 s. A los 6 minutos seguía en la pantalla de la hora, sin Dock ni Finder. Mejor segundo: 25 cuadros.
- El mouse (Razer 1532:00b0) no se movía y el teclado (Habit) no aparece en ningún LOG: la Pi nunca lo vio. Un LOG
  anterior sí tenía ~2400 movimientos del mismo mouse.
- Para saber dónde falla, el LOG ahora dice: cada 2 minutos `[mon] input` (teclas y movimientos que llegaron a macOS,
  informes del USB); el estado de cada puerto del hub; `[usb] failed ... : motivo` si un aparato falla antes de decir qué
  es; si un aparato no tiene teclado o mouse con el protocolo simple; los 3 primeros informes de cada teclado/mouse y sus
  errores. Un aparato que no contesta después de recibir su dirección tiene un segundo intento 200 ms después.
- Probado en QEMU: aparecen las líneas y los contadores suben al mover el mouse y tocar una tecla.
- Fotos de la Pi: los campos de la pantalla de bloqueo salen con puntas (pentágonos) en vez de bordes redondeados, y no
  llega al escritorio. En QEMU, sin GPU, todo se dibuja bien con la CPU. En la Pi, macOS encuentra el dispositivo Metal de
  la V3D y Core Animation dibuja con el plug-in, que todavía está a medio hacer. Las esquinas en línea recta parecen una
  distancia (`length`/raíz cuadrada) mal calculada en los shaders: en 4.2 la raíz va por la SFU (escritura a un registro
  mágico, resultado en r4), no como en 7.1. Hasta arreglar eso: `GPU=0 bash build.sh --actualizar` deja el driver fuera
  y todo se dibuja con la CPU, como en QEMU.
- Revisión de la GPU: el cálculo de raíz cuadrada de la 4.2 está bien. Mesa lo hace igual que en la 7.1, sin el r4
  antiguo. Sospecha nueva: el plug-in reconoce las formas de Core Animation (por ejemplo, esquinas redondeadas) por
  números leídos en macOS 27, que en 15.6.1 pueden ser otros. Prueba: `MALUM_OFF=wsair bash build.sh --completo`
  arma el disco con un servicio que escribe `wsair` en `/private/tmp/malum_off` en cada arranque. Así solo dibujan los
  caminos escritos a mano del plug-in, sin los shaders de Core Animation compilados para la GPU. Si los campos salen
  redondos, la falla está en esos shaders; si siguen con puntas, en cómo el plug-in lee las formas de macOS 15.

## 31/12: sin GPU llega al escritorio en la Pi; el mouse

- `GPU=0`: Dock y Finder a los 244 s, fondo a los 440 s. El teclado Habit (1c4f:0084) ahora aparece. Llegaron unos 3000
  movimientos del mouse Razer (1532:00b0), pero en pantalla la flecha no se movía. El Razer manda 1000 informes por
  segundo y cada uno era una interrupción para el driver HID de macOS. Ahora sale como mucho uno por cada lectura del USB
  (unas 100 por segundo), con el movimiento sumado. El LOG cuenta `mouse-sent`, `mouse-irq`, el movimiento que espera y
  los buffers libres del mouse.
- Un primer intento mandaba el mouse desde cada lectura del USB aunque no hubiera informes, y en QEMU macOS se colgaba
  (fallas en diskarbitrationd y lsd, y un panic). Revisar la cola de virtio desde la interrupción del reloj, sin informes
  de por medio, no es seguro. Ahora solo se hace cuando llega un informe, como antes.
- Probado en QEMU: no se cuelga, los movimientos llegan a macOS (`mouse-sent` igual a los informes) y la flecha se mueve.
