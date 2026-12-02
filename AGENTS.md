# AGENTS.md

Guidance for coding agents working in this repository.

## What this is

**Cedar** is a 2D renderer in C++20 over OpenGL 3.3 core. It draws; it does
not own a window, a loop, input or widgets. See [README.md](README.md).

It was split out of salal (`../salal`), a game engine, which now fetches it
pinned to a tag, as does sitka (`../sitka`), the component library built on
it. A change here reaches them through a tag bump, so an API change is a
breaking change for two repos and for the games behind salal.

## Layout

- `libs/core` is `cedar::core`: math types, colour, rect, styles, UTF-8, the
  log, resource paths. It names no GL.
- `libs/renderer` is `cedar::renderer`: `Primitives`, the batcher, fonts,
  vector/SVG, render targets and the backend seam. `shaders/` is the base
  shader's GLSL and `tests/` holds fixtures and the shader-hook tests.
- Sources sit under a `cedar/` folder in each library, which is the include
  prefix: `#include <cedar/primitives/Primitives.h>`. Everything is in
  namespace `cedar`.

## Rules

- **GL stays behind the backend.** No public header outside
  `cedar/backend/gl/` reaches a GL, GLES, GLFW or glad header, and the
  renderer exports no GL link. `cedar_check_layering()` in the root
  `CMakeLists.txt` fails the configure otherwise.
  [docs/renderer-boundary.md](docs/renderer-boundary.md) is the design.
- **`core` depends on nothing but glm.**
- **No floating-point contraction.** Cedar's sources and tests compile with
  `-ffp-contract=off` (`cedar_strict_floating_point`): the tessellator's
  predicates and the tests that assert computed pixels rely on it.
- **Nothing game-specific goes in.** What is already here that is
  (`WorldCamera`, the tile atlas, the baked pass) is listed in the README as
  unfinished, not a pattern to extend.
- The docs under `docs/` are normative for what they cover. They were written
  in salal, so "a game" in them means any consumer.

## Conventions

Salal's, which are worldsim's, so code moves between the repos without
reformatting. `.clang-format` and `.clang-tidy` are copied from there, and CI
checks clang-format 21.

| Thing | Style |
|---|---|
| Classes, structs, enums | `PascalCase` |
| Functions and methods | `camelCase` |
| Variables and members | `camelCase`, no prefix |
| Constants | `k` prefix |
| Files | headers and implementation side by side, `#pragma once` |

Tabs, width 4, column limit 140, braces attached, designated initializers where
a call takes several parameters. Names are whole readable words: no one- or
two-letter variables, parameters or namespace aliases, loop indices and `x`,
`y`, `z` excepted.

When you replace something, delete what it replaced in the same commit. No
flags for the old path, no functions kept for reference, no TODO comments.

New scripts and tooling are Node (ESM, `.mjs`). No Python.

## Build and test

```
cmake --preset default -DCMAKE_BUILD_TYPE=Debug     # or: cmake --preset windows
cmake --build --preset default
ctest --test-dir build -C Debug
```

Each library's `*.test.cpp` files become `cedar_<lib>_tests` through
`cedar_add_tests` (`cmake/CedarTesting.cmake`). The GL tests open a hidden
GLFW window; they assert computed values, never stored images.

A consumer gets two build steps with the renderer:
`cedar_base_shader(<target>)` (`cmake/CedarBaseShader.cmake`,
[docs/shader-hooks.md](docs/shader-hooks.md)) assembles the base shader with
the consumer's hooks and checks it with `glslangValidator`, and
`cedar_art(<target> <dir>)` (`cmake/CedarArt.cmake`) checks and embeds a
folder of SVG.

After a change here, build salal and sitka against it before tagging: in each,
`cmake --preset local` uses the checkout beside it.
