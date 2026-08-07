# linux-capture-audio-obs

Plugin nativo para OBS Studio (C, libobs) que captura el audio de una
**aplicación específica** en Linux usando PipeWire — el equivalente en Linux
de "Audio Capture (Session)" de Windows.

## Cómo funciona

La fuente registra un stream de PipeWire (`PW_DIRECTION_INPUT`) sobre un
**sink virtual** (`support.null-audio-sink`) al que se enlazan explícitamente
los puertos de salida de la aplicación seleccionada:

```text
App objetivo ──(link)──▶ [sink virtual] ──▶ pw_stream (INPUT) ──▶ OBS
```

Ventajas:

- Reconexión automática cuando la aplicación se cierra y vuelve a abrirse.
- Mezcla por PipeWire de todos los puertos de la aplicación.
- No depende de la política automática de links de WirePlumber.
- Cada fuente de OBS tiene su propio sink y volumen independiente.

El audio se entrega a OBS mediante `obs_source_output_audio()`; OBS se encarga
del resampling y del mezclado final.

## Requisitos

Se necesita OBS Studio, PipeWire y WirePlumber. El plugin debe compilarse en
la misma máquina donde se usará, contra las versiones locales de `libobs` y
PipeWire. No copies el directorio `build/` desde otra computadora.

| Dependencia | Ubuntu/Debian | Fedora | Arch |
|---|---|---|---|
| OBS + headers | `obs-studio libobs-dev` | `obs-studio obs-studio-devel` | `obs-studio` |
| PipeWire/SPA dev | `libpipewire-0.3-dev libspa-0.2-dev` | `pipewire-devel` | `pipewire` |
| Build | `build-essential cmake ninja-build pkg-config` | `gcc cmake ninja-build pkgconf-pkg-config` | `base-devel cmake ninja pkgconf` |
| Runtime | `pipewire pipewire-pulse wireplumber` | `pipewire wireplumber` | `pipewire wireplumber` |

En Ubuntu/Mint, si ya usas PipeWire, instala la capa compatible cuando sea
necesario:

```bash
sudo apt update
sudo apt install pipewire pipewire-pulse wireplumber
```

## Compilar desde Git

```bash
git clone https://github.com/tacosandtypescript-debug/linux-capture-audio-obs.git
cd linux-capture-audio-obs
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
```

Si Ninja no está instalado, elimina `-G Ninja` y CMake usará Makefiles.

## Instalar para el usuario

La forma recomendada, sin permisos de administrador, es:

```bash
./scripts/install-test.sh
```

El script detecta OBS normal, Snap y Flatpak, compila el plugin en la máquina
actual y lo instala en el perfil de usuario junto con los idiomas. Reinicia
OBS completamente antes de probarlo.

Para OBS instalado normalmente, también se puede instalar manualmente:

```bash
mkdir -p ~/.config/obs-studio/plugins/linux-capture-audio-obs/bin/64bit
mkdir -p ~/.config/obs-studio/plugins/linux-capture-audio-obs/data
install -m 0644 build/linux-capture-audio-obs.so \
  ~/.config/obs-studio/plugins/linux-capture-audio-obs/bin/64bit/
cp -r data/locale \
  ~/.config/obs-studio/plugins/linux-capture-audio-obs/data/
```

> **OBS Flatpak:** usa `./scripts/install-test.sh`. El plugin debe compilarse
> contra el SDK/libobs incluido por la versión de OBS Flatpak instalada. Un
> `.so` compilado contra otra versión de libobs puede no cargar dentro del
> sandbox.

## Instalar globalmente

Después de compilar:

```bash
sudo cmake --install build
```

Para que OBS busque el plugin en las rutas habituales, configura el build con
`-DCMAKE_INSTALL_PREFIX=/usr`, como en el ejemplo anterior. La ruta exacta
puede variar según la distribución.

CMake no incluye un target `uninstall` por defecto. Para desinstalar, revisa
`build/install_manifest.txt` y elimina los archivos listados, o borra
manualmente el módulo y el directorio de idiomas instalados.

## Uso

**Una fuente captura una aplicación.** Para capturar varias, añade una fuente
por aplicación:

1. Añade **App Audio Capture (PipeWire)** desde *Sources → +*.
2. En **Aplicación**, selecciona una app del desplegable o escribe su nombre.
3. En **Coincidir por**, elige prioridad por nombre del binario o de la app.
4. Activa **Invertir selección** para capturar todo excepto la aplicación.
5. Pulsa **Refresh** para actualizar la lista.

Las aplicaciones que están produciendo audio aparecen primero y se marcan con
«(sonando)». La selección se puede escribir manualmente aunque la aplicación
esté inactiva.

## Pruebas y diagnóstico

Validación local del código:

```bash
cmake --build build
python3 -m compileall -q test/e2e
```

Las pruebas E2E completas requieren OBS activo con WebSocket, PipeWire,
WirePlumber y reproductores de audio disponibles:

```bash
python3 test/e2e/run_tests.py
```

Diagnóstico de PipeWire:

```bash
wpctl status
pw-cli ls Node
pw-top
```

Los logs del plugin usan el prefijo `[linux-capture-audio-obs]`.

## Publicar y empaquetar

El repositorio contiene código fuente, CMake, idiomas, scripts y pruebas. Los
directorios `build/`, `build-apt/` y `.freebuff/` son locales y están excluidos
por `.gitignore`.

Antes de publicar:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
python3 -m compileall -q test/e2e
```

Para generar un paquete CPack:

```bash
cmake --build build --target package
```

El paquete contiene el módulo compilado y los idiomas, pero **no es universal**:
debe generarse por arquitectura, distribución y versión de OBS/libobs de
 destino. Para compartir el proyecto, publica el código fuente en Git; no
subas el `.so` ni los directorios de build.


## Estructura

```text
src/
├── plugin-main.c        # Entrada del módulo OBS
├── pipewire-common.c/h  # Thread loop, stream y salida de audio a OBS
├── app-enum.c/h         # Enumeración de apps, puertos y sink por defecto
└── app-capture.c/h      # Fuente OBS, sink virtual, links y UI
```

## Licencia

GPL-2.0-or-later. Consulta `LICENSE`.
