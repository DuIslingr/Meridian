# The border between Meridian and a port

Meridian knows no game. What it needs to know about one, the port tells it; what a port changes in its game stays in the port.
`tools/check_neutral.py` runs with the tests and fails when code of the base names a game or asks which one is running.

## What a port gives

| Where | What |
|---|---|
| `nxrt::host::Game` (`include/nxrt/host.h`) | the steps of a start: register the game, set defaults, put hooks in, the main thread exists |
| `nxrt::game::Info` (`include/nxrt/game.h`) | the facts and tables below |
| `sites/sites-<module>.txt` | the addresses it hooks or changes, read when the game is lifted |
| its ini file | settings; `nxrt::host::set_defaults` changes a default without overruling the player |

Every field of `Info` is optional except the identity. The comments in `game.h` say what each does; in groups:

| Group | Fields |
|---|---|
| Identity | `id`, `title`, `product`, `program_id`, `version`, `languages`, `platform` (Switch 1 or 2), `save_folder` |
| Facts that change an answer | `nvn_api_minor`, `movie_fail_at_open`, `movie_video_decoder`, `no_movies_default`, `present_interval_hz`, `max_fps`, `upscale_in_compute`, `vi_hdr_status_sdr` |
| Content | `other_editions`, `merged_addons` |
| Settings menu | `menu_hide`, `settings_section` |
| `title_defaults` | what the services say about the title: languages, save sizes, main thread, user name |
| `timestep` | where the game computes its frame step, for frame rates it was not made for |
| `play_defaults`, `play` | play mode: the names of the game's actions, factory bindings, camera and menu hooks (`src/gfx/play/play_game.h`) |
| `prompts` | the game's button icons, for drawing those of the player's controller |
| `probes` | what the test tooling can read and do in the game |

A new port starts with the identity alone. A table that is null switches its feature off.

## Hooks

A hook works only at an address the lifter was told about, since the call is compiled into the lifted code:

    # sites/sites-main.txt, full addresses of the game version the port is for
    entryhook 0x7100123450        # may replace the function
    midhook   0x7100123470        # may finish the function from here
    inline    0x7100123480        # sees and changes the registers
    patch     0x7100123490 52800020 52800040

```cpp
static void hooks(const nxrt::host::Context& ctx) {
    nxrt::hook_add_entry(ctx.base("main") + 0x123450, [](Ctx* c, uint64_t, void*) -> int {
        c->x[0] = 1;      // the function's result
        return 1;         // handled: the game's own function does not run
    });
}
```

All kinds of site are described in `recomp/nxrecomp/program.py` (`load_sites`), the calls in `include/nxrt/hooks.h`. A game's code moves with
every update, so a site list belongs to one version; `patch` checks the old word and stops the build when it differs.

A game's own function can be called from a hook with `nxrt::dispatch_call` (`include/nxrt/dispatch.h`), and `include/nxrt/memory.h` says whether an
address may be read.

## Formats of one developer

Code for file formats and engines shared by several games of one developer is an add-on, a library of its own beside the base:
`addons/monolith` is the example. It registers itself through the same public headers a port uses.

## What is still in the base and should not be

- **Words.** Play mode's settings speak of beams, a visor and a morph ball: the first game of this runtime was Metroid Prime Remastered. A port
  names its own actions with `play::GameVocabulary`, but the sections `[aim]`, `[camera]` and `[tweaks]` of `controls.ini` keep their form.
- **Effects.** Some graphics settings change shaders by their hash and do nothing in any other game. They are off or harmless elsewhere.
- **Test tooling.** `tt::GameState` has fields such as `missiles`.
- **The launcher** (Windows) shows pages for settings only some games have.

## Tests of a port

Folders in `NXRT_GAME_DIRS` are built with the runtime, each making `nxrt_game_<id>`. With `NXRT_TEST_GAME=<id>` the runtime's test programs
register that module instead of the made-up one in `runtime/tests/fixture_game`, and also run the port's `tests/*.cpp` and `tests/core/*.cpp`.
