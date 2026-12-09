Ends two kinds of long frames in FINAL FANTASY VII REBIRTH while the game streams a new area in: the stutter when running into new scenery, and the hitch the first time the camera turns to something not seen yet.

- **Upload memory kept.** Unreal Engine keeps only 5 of the 4 MB pages it copies streamed textures through and creates the rest again at every burst of streaming, dozens at a time, each one a wait for Windows under a lock the renderer needs. The add-on raises the engine's own setting to 64: in our test route the game created 87 to 99 pages as it is and 0 to 10 with the add-on.
- **No more waiting for the log.** ReShade writes each log line to the disk before the game goes on, which takes 5 to 30 ms while the game streams. An add-on that logs on one of the game's threads at that moment (RenoDX does at every new root signature the game creates) holds the frame that long. While this add-on is loaded, ReShade's log goes through Windows' file cache: a line costs microseconds, is on the disk about a second later, and a crash of the game still loses none. `CachedLog=0` leaves the log as ReShade opens it.
- **Measured** with ray-traced lighting on (a median frame of 18.5 ms), three runs each: the slowest frame of a 37-second route went from 28-54 ms to 28-30 ms, and the time lost in frames 10 ms or more over the median from 10-162 ms to 0-21 ms.
- The ReShade overlay shows how many upload pages are alive and how many the game created and released, and switches both settings at once.

The add-on changes no file of the game or of ReShade: one number in the running game's memory and the mode of ReShade's open log file, both put back when it unloads.

**Requires ReShade 6.x with full add-on support** (DirectX 12). Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`. Tested with game build 23447986 (Steam, October 2026), ReShade 6.8.0 and an RTX 5070 Ti. See the README for details and settings.
