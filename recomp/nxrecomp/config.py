# SPDX-License-Identifier: GPL-3.0-or-later
"""The per-game configuration seam.

Everything game-specific that the generic lifter must not know lives in a `GameConfig` subclass in the port's own
config file (selected with --game <file.py>). Most games need none. smo-recomp kept this knowledge inside its
lifter (sdklift_rules.txt, "nerve" RTTI naming, NPDM / version checks, base-to-update symbol matching); here the
lifter only asks the config. The default config is a neutral one that lifts a module as it is.
"""
import importlib
import importlib.util
import os


# Where the modules of a process go when nothing else is said. The runtime maps a module at the base it was lifted for; it keeps
# 0x7100000000 (main) and 0x7500000000 up to its heap at 0x7800000000 (everything else) free for them (nxrt/memory.h). 1 GiB each.
_BASES = {'main': 0x7100000000, 'sdk': 0x7500000000, 'rtld': 0x7700000000,
          'subsdk0': 0x7600000000, 'subsdk1': 0x7640000000, 'subsdk2': 0x7680000000, 'subsdk3': 0x76C0000000,
          'subsdk4': 0x7740000000, 'subsdk5': 0x7780000000, 'subsdk6': 0x77C0000000,
          'subsdk7': 0x7540000000, 'subsdk8': 0x7580000000, 'subsdk9': 0x75C0000000}


def default_base(name):
    """The guest address of a module by its file name in the ExeFS."""
    return _BASES.get(name, _BASES['main'])


class ModuleSpec:
    """One module of the program: where it is mapped and how it is lifted."""

    def __init__(self, name, base, source=None, kind='nso'):
        self.name = name              # 'main', 'sdk', 'subsdk0', ...
        self.base = base              # guest address of the module's first byte
        self.source = source          # default input path (relative to the game's work dir) or None
        self.kind = kind              # 'nso' | 'nx_elf' | 'static_elf'


class GameConfig:
    name = 'generic'

    # modules of the program, in load order
    modules = []                      # [ModuleSpec]

    # guest address -> name of a host handler `h_<name>` that REPLACES the guest function (called as h_<name>(Ctx *c)).
    # Direct calls, indirect calls (call_indirect) and tail calls to that address all go to the handler.
    overrides = {}

    # extra function entries the discovery cannot see (offsets are module-relative), per module name
    extra_entries = {}

    # instruction patches: file of `<address> <original word> <new word>` lines (see program.load_patches), or None
    patches = None

    # a function with more than this many instructions is compiled with optnone (bounded compile time); the build's
    # time-limit fallback (cmake/nx_cc_launcher.py) lowers it when a file still takes too long
    optnone_insns = 20000

    # the condition flags of a function in a local variable instead of the Ctx (flags.py); off only to compare
    local_flags = os.environ.get('NXRECOMP_LOCAL_FLAGS', '1') != '0'

    # host function names to treat as noreturn-like terminators (none by default)
    noreturn_imports = ()

    # a hook the game config may use to name functions in the generated code's comments: addr -> str
    def function_name(self, module, addr):
        return None


def load_game(name):
    """The GameConfig instance (class `Config`) of a game: the path of its config file, or the name of a folder of recomp/games."""
    if not name or name == 'generic':
        return GameConfig()
    if name.endswith('.py'):
        path = os.path.abspath(name)
    else:
        here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        path = os.path.join(here, 'games', name, 'config.py')
    spec = importlib.util.spec_from_file_location('nxrecomp_game_config', path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.Config()
