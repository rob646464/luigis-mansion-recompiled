# Third-party code

| Path | Source | License |
|------|--------|---------|
| `decomp/` | [SomeJakeGuy/lm-decomp](https://github.com/SomeJakeGuy/lm-decomp) @ `c347326b12c38281c5528d36bda6334997fa8d3c` | CC0 1.0 (`decomp/LICENSE`) |
| `libs/JSystem/`, `include/global.h`, `include/helpers/`, `src/port/os/OS{Thread,Mutex,Context}.cpp` | [TwilitRealm/dusklight](https://github.com/TwilitRealm/dusklight) @ `2c4960dcdfaedf9b0c96e2410a1cca2bc1657131` (adapted) | CC0 1.0 |
| `extern/aurora/` | [encounter/aurora](https://github.com/encounter/aurora) (submodule) | MIT |
| `data/button_prompts/`, the texture table in `src/recomp/button_prompts.cpp` | [Venomalia/UniversalDynamicInput](https://github.com/Venomalia/UniversalDynamicInput) @ `72e77b516d491bfc0158fbc7f83f2af2f9e87fd4` (controller symbols resized; which textures hold a button and where) | CC0 1.0 |
| `llvm/bin/clang.exe`, `llvm/bin/lld-link.exe` (release packages only, copied at install time; not in this repository) | [LLVM Project](https://llvm.org) | Apache-2.0 WITH LLVM-exception (`packaging/LLVM-LICENSE.TXT`, installed as `llvm/LLVM-LICENSE.TXT`) |

lm-decomp does not accept AI-assisted contributions. Code in this repository that was
written with AI assistance must not be submitted upstream to lm-decomp.

This project contains no Nintendo assets or code from the retail executable.
Users must provide their own disc dump.
