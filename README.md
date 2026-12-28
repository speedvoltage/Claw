# Claw

Claw is an open-source level editor for GoldSrc and Xash3D on Windows and Linux.

## Pull requests

**All pull requests must target `dev`.** Start your branch from the latest `dev`. We use `beta` for community testing and `main` for stable releases.

Keep each PR focused on **one issue**. Include changes to shared code when the fix or feature depends on them. Open separate PRs for unrelated changes.

- For **bug fixes**, include before-and-after screenshots or a short video whenever possible.
- For **new features**, include a short video showing how the feature works.

## C++ conventions

Claw uses C++20, Qt 6 and Valve-inspired naming conventions. Follow the surrounding code and reuse existing functions where possible.

- Prefer free functions for calculations, structs for data and classes for state or ownership.
- Use RAII and respect Qt's parent-child ownership rules.
- Preserve file formats, settings keys and Qt overrides.

### Naming

| Kind | Examples |
| --- | --- |
| Files and directories | `snake_case`, as in `brush_cuts.h` and `brush_cuts.cpp` |
| Classes and structs | `CBrushEditor`, `BrushBounds_t` |
| Scoped enums and values | `EditMode`, `EditMode::Rotate` |
| Functions and methods | `FindBrush()`, `SetEditMode()`, `IsVisible()` |
| Booleans, indices and counts | `bVisible`, `iFace`, `nFaces` |
| Floats and doubles | `flSpeed`, `dblDistance` |
| Strings and C strings | `strName`, `pszText` |
| Pointers and callables | `pBrush`, `fnApply` |
| Vectors and angles | `vecPosition`, `angRotation` |
| Objects and containers | `Document`, `SelectedBrushes` |
| Members and globals | `m_pBrush`, `m_bEnabled`, `g_bDebugMode` |
| Constants | `MAX_FACES`, `SNAP_RADIUS` |

### Formatting

Those are mainly guidelines. I am not going to be too annoying with this, but for the sake of consistency:
- Use `#pragma once` in headers. Do not add an indentation level inside `namespace claw`.
- Prefer four spaces per level over tabs for consistency.
- Put opening braces and `else` on their own lines. Even a single unbraced statement goes on the next line.
- Leave spaces inside nonempty parentheses, as in `FindBrush( iIndex )`. Keep empty parentheses together, as in `IsVisible()`.
- Put one statement per line and separate logical steps with a blank line.
- Attach `*` and `&` to the variable name, as in `CBrush *pBrush` and `const Vec3 &vecNormal`.
- Use `nullptr` and qualify standard library names with `std::`.

```cpp
void CBrushEditor::SetSelection( CBrush *pBrush )
{
    if ( m_pSelectedBrush == pBrush )
        return;

    m_pSelectedBrush = pBrush;
    UpdatePreview();
}
```

## Build and run

Both platforms require x86-64, Git, CMake 3.21+ and **Qt 6.10.2**. The Qt version must match exactly. Use shared libraries, private headers and Shader Tools (`qsb`). Map views require a Vulkan 1.1+ driver.

Clone the `dev` branch and run the build commands from the repository root.

```sh
git clone --branch dev https://github.com/speedvoltage/Claw.git
cd Claw
```

### Windows

Install Visual Studio 2022 with **Desktop development with C++**, the Windows SDK and **C++ CMake tools for Windows**. Install the **Qt 6.10.2 MSVC 2022 64-bit** kit with Shader Tools and the Vulkan SDK. If you installed Qt outside `C:\Qt\6.10.2\msvc2022_64`, set `CMAKE_PREFIX_PATH` to your Qt kit folder.

#### Visual Studio solution

Double-click `src\create_solution.bat` or run it from the repository root.

```bat
.\src\create_solution.bat
```

The script generates and opens `build\windows-vs2022\Claw.sln`. Select **Debug** or **Release** and press **F5** to run Claw. To generate the solution without opening it, add `--no-open`.

#### Command-line build with Ninja

Open the **x64 Native Tools Command Prompt for VS 2022** in the repository root. Put CMake and Ninja on `PATH`, check that `VULKAN_SDK` points to your SDK folder and adjust the Qt path below.

```bat
set "CMAKE_PREFIX_PATH=C:\Qt\6.10.2\msvc2022_64"
set "PATH=%CMAKE_PREFIX_PATH%\bin;%PATH%"
cmake --preset windows-release
cmake --build --preset windows-release
build\windows-release\Claw.exe
```

### Linux (Ubuntu 26.04)

```bash
sudo apt install g++ cmake ninja-build pkg-config libvulkan-dev \
    qt6-base-dev qt6-base-private-dev qt6-shader-baker \
    libwayland-dev libwayland-bin wayland-protocols

cmake --preset linux-release -DCLAW_QSB=/usr/lib/qt6/bin/qsb
cmake --build --preset linux-release
./build/linux-release/claw
```

For a **Debug** build with Ninja on either platform, replace `release` with `debug` in both preset names and the executable path.
