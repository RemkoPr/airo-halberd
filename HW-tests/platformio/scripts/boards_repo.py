"""PlatformIO pre-script: take the board variant from the airo-nrf52840-boards repo.

The variant (pins, mbed libraries, flags) lives only in that repo. Where it is read from:
  1. HALBERD_BOARDS_DIR - a local checkout (the repo root, its src/ or its src/variants/).
  2. Otherwise a cached sparse clone of the online repo in platformio/.boards-cache/.
     HALBERD_BOARDS_URL / HALBERD_BOARDS_REF choose another remote or branch, and
     HALBERD_BOARDS_UPDATE=1 pulls the cache before building (otherwise it is only cloned once).
"""
import os
import subprocess
import sys
from pathlib import Path

Import("env")  # noqa: F821  (provided by SCons)

DEFAULT_URL = "https://github.com/RemkoPr/airo-nrf52840-boards.git"


def fail(msg):
    sys.stderr.write(f"\n*** boards repo: {msg}\n\n")
    env.Exit(1)  # noqa: F821


def git(*args, cwd=None):
    return subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)


def find_variants(base: Path):
    for cand in (base, base / "variants", base / "src" / "variants"):
        if (cand / variant).is_dir():
            return cand
    return None


def cached_clone() -> Path:
    cache = Path(env["PROJECT_DIR"]) / ".boards-cache"  # noqa: F821
    url = os.environ.get("HALBERD_BOARDS_URL", DEFAULT_URL)
    ref = os.environ.get("HALBERD_BOARDS_REF", "main")
    if not (cache / ".git").is_dir():
        print(f"boards repo: cloning {url} ({ref}) into {cache}")
        r = git("clone", "--depth", "1", "--filter=blob:none", "--sparse", "--branch", ref, url, str(cache))
        if r.returncode:
            fail(f"git clone failed:\n{r.stderr}\nSet HALBERD_BOARDS_DIR to use a local checkout.")
        r = git("sparse-checkout", "set", "src/variants", "src/bootloaders", cwd=cache)
        if r.returncode:
            fail(f"git sparse-checkout failed:\n{r.stderr}")
    elif os.environ.get("HALBERD_BOARDS_UPDATE") == "1":
        print("boards repo: updating cache")
        r = git("pull", "--ff-only", cwd=cache)
        if r.returncode:
            print(f"boards repo: update failed, using the cached copy ({r.stderr.strip()})")
    return cache


variant = env.BoardConfig().get("build.variant")  # noqa: F821
if not variant:
    fail("the environment sets no board_build.variant")

local = os.environ.get("HALBERD_BOARDS_DIR", "").strip()
if local:
    base = Path(local).expanduser()
    source = f"local checkout {base}"
else:
    base = cached_clone()
    source = f"cached clone {base}"

variants_dir = find_variants(base)
if variants_dir is None and not local:
    print("boards repo: variant missing from the cache, updating it")
    git("pull", "--ff-only", cwd=base)
    variants_dir = find_variants(base)
if variants_dir is None:
    fail(f"variant {variant} not found in the {source}. Push the repo, or point "
         "HALBERD_BOARDS_DIR at a checkout that has it.")

print(f"boards repo: variant {variant} from {variants_dir}")
env.BoardConfig().update("build.variants_dir", str(variants_dir))  # noqa: F821
