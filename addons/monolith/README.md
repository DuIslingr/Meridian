# monolith

For games by Monolith Soft (the Xenoblade series), kept out of the base because only they use it. A port links `nxrt_monolith`.

| Header (`nxrt/monolith/`) | What it does |
|---|---|
| `archives.h` | mods for the `.ard` archives, files and single bytes |
| `picture.h` | view distance, depth of field, motion blur, outlines |
| `shadows.h` | shadow resolution |
| `fov.h` | field of view of the player's camera |
| `wide.h` | a picture wider than 16:9, with the menus in their own shape |
| `frame_rate.h` | rates above 60: which one is wanted, and what counts frames brought back to its speed at 60 |
| `textures.h` | how much the texture streamer may load at a time |
| `graphics_config.h` | the game's own graphics file as a page of the settings menu |
| `jpeg.h` | JPEG pictures of the menus, decoded by the host |
| `frame.h` | the frame wait, asleep instead of spinning |
| `regions.h` | memory regions always use their mutex: crashes at start |

The headers know what to do; where in the program is up to each port, which gives the addresses of its version of the game.

`tools/shaders_from_dump.py` converts the shaders in the player's own copy of the game (`tools/shader-converter` does the work).
