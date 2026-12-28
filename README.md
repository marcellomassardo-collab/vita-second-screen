# Vita Second Screen

The PS Vita as a second screen of a Windows PC, over the USB cable: the PC sends its pictures, the Vita's touch screen
and buttons come back as the mouse.

- **Vita**: the *Second Screen* app (`VSCR00001`, this repository). It borrows the USB line of
  [vitacompanion](https://github.com/marcellomassardo-collab/vitacompanion/tree/schermo) (the `schermo` branch:
  the line lent to an app, and a Vita on the PC's cable that stays reachable with its panel dark after 10 minutes).
- **Windows**: `SecondScreen.exe`, from [vita-pc](https://github.com/marcellomassardo-collab/vita-pc/tree/vsr-cpp)
  (the `vsr-cpp` branch): the desktop copied from the graphics card, JPEG in three strips the Vita decodes on its
  three cores (about 35 pictures a second), touch and buttons into mouse moves and clicks.
- **The virtual monitor**: the [Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver)
  at 960x544, so the Vita is one screen more, shown 1:1, and not a copy of another. It joins the desktop only while
  the Vita shows it.

## Install

Run **SecondScreenSetup.exe** from the [releases](../../releases) (as administrator: the driver) with the Vita on the
cable and vitacompanion running. It puts the program in the Start menu, installs the virtual monitor and, on the Vita,
the app and the new vitacompanion (the old plugins kept as `.bak_secondscreen`), then restarts the Vita.
*Installed apps > Vita Second Screen* takes the Windows part away again.

## Use

Start menu > **Vita Second Screen**: the app opens on the Vita by itself and shows the virtual monitor. The same entry
again stops it (or START+SELECT on the Vita); the app closes 5 seconds after the PC stops sending.
The Vita's screen stays lit while the picture changes; a still one goes dark after 10 minutes, to spare the OLED, and is
lit again when something moves.
On the Vita: touch = left button, Cross = left click, R = right click, up/down = wheel.
A Vita viewer on the PC keeps the USB port to itself: close it first.

## Build

The app: [VitaSDK](https://vitasdk.org), and vitacompanion's build for its kernel stub.

    cmake -S vita -B vita/b -G Ninja -DVC_BUILD=<vitacompanion build> -DVC_INCLUDE=<vitacompanion>/include
    ninja -C vita/b

The PC side and the installer: see vita-pc's `CMakeLists.txt` (target `SecondScreenSetup`).

---

With the help of [Claude Code](https://claude.com/claude-code) :)
