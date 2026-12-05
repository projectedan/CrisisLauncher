# What this package carries, and under which licences

The launcher and the three ports are free software under the GNU General Public License, version 3 (`LICENSE`).
Their source code: https://github.com/projectedan/CrisisLauncher.

Everything else in the package keeps its own licence. The tables below name each part, its licence, and where the
licence's text is: in `licenses\` at the top of the package, or in a file that travels beside the part itself.

## The launcher (`CrisisLauncher.exe`, `SDL3.dll`, `assets\`)

| Part | Licence | Text |
|---|---|---|
| Crisis Launcher | GPL-3.0 | `LICENSE` |
| raylib 5.5, linked into the exe, with the libraries it bundles (GLFW, the stb headers and others) | zlib/libpng | `licenses\raylib.txt` |
| SDL 3 (`SDL3.dll`), reads controllers | zlib | `licenses\SDL3.txt` |
| Barlow Condensed (fonts) | SIL Open Font License 1.1 | `assets\fonts\BarlowCondensed\OFL.txt` |
| Share Tech Mono (font) | SIL Open Font License 1.1 | `assets\fonts\ShareTechMono\OFL.txt` |

## Each game's folder (`games\tc2`, `games\tc3`, `games\cz`)

The three folders hold the same parts; only the port's own code and data differ.

### The port (`game\ps2EntryRunner.exe`, `config\`, `tools\`, `ps2xRuntime\`, `src\`)

| Part | Licence | Text |
|---|---|---|
| The port's own code, scripts and data (hooks, the Quick Menu, the pretend light gun, the function and pipeline lists) | GPL-3.0 | `LICENSE` |
| PS2Recomp by ran-j (runtime, IOP, recompiled-code headers), with this project's changes | GPL-3.0 | `LICENSE` |
| Picture-decoder (IPU) code taken from PCSX2 | GPL-3.0-or-later | `licenses\GPL-3.0.txt` |
| raylib 5.5, linked into the exe | zlib/libpng | `licenses\raylib.txt` |
| Dear ImGui 1.92.7 and rlImGui, linked into the exe | MIT; zlib | `licenses\Dear-ImGui.txt`, `licenses\rlImGui.txt` |

### Video libraries beside the runtime (`game\*.dll`)

These come as one prebuilt set: FFmpeg n7.1, the LGPL build from
https://github.com/System233/ffmpeg-msvc-prebuilt (release `n7.1-241205`, `lgpl-amd64-shared`), with the libraries
that build depends on. The ports use it to decode the games' movies. FFmpeg is used here under the LGPL: it is
linked as separate DLLs, which you may replace with your own build of the same version.

| Part | Files | Licence | Text |
|---|---|---|---|
| FFmpeg n7.1 | `avcodec-61`, `avdevice-61`, `avfilter-10`, `avformat-61`, `avutil-59`, `swresample-5`, `swscale-8` | LGPL-2.1-or-later | `licenses\LGPL-2.1.txt`, `licenses\FFmpeg.md` |
| SDL 2 | `SDL2.dll` | zlib | `licenses\SDL2.txt` |
| zlib | `zlib1.dll` | zlib | `licenses\zlib.txt` |
| FreeType | `freetype.dll` | FreeType License (FTL) | `licenses\FreeType-FTL.txt` |
| HarfBuzz | `harfbuzz.dll` | MIT ("Old MIT") | `licenses\HarfBuzz.txt` |
| Brotli | `brotlicommon`, `brotlidec`, `brotlienc` | MIT | `licenses\Brotli.txt` |
| libjxl | `jxl`, `jxl_cms`, `jxl_threads` | BSD-3-Clause | `licenses\libjxl.txt` |
| OpenEXR and Imath | `OpenEXR*-3_3`, `Iex-3_3`, `IlmThread-3_3`, `Imath-3_1` | BSD-3-Clause | `licenses\OpenEXR.md`, `licenses\Imath.md` |
| libwebp | `libwebp*`, `libsharpyuv` | BSD-3-Clause | `licenses\libwebp.txt` |
| libass and libvpx, built into the FFmpeg DLLs | | ISC; BSD-3-Clause | `licenses\libass.txt`, `licenses\libvpx.txt` |

### PCSX2's renderer and sound cores (`bridge\gs`, `bridge\spu2`)

| Part | Files | Licence | Text |
|---|---|---|---|
| The GS bridge (from the Fukami project), wrapping PCSX2 2.8.2's GS renderer, with this project's patch | `rrv-pcsx2-gs-bridge.dll` | GPL-3.0-or-later | `licenses\GPL-3.0.txt` |
| PCSX2 2.8.2's SPU2 sound core, wrapped the same way | `tc3-pcsx2-spu2.dll` | GPL-3.0-or-later | `licenses\GPL-3.0.txt` |
| PCSX2's data and shaders (`resources\`: game index, disc database, shaders, sounds, icons) | `resources\` | GPL-3.0-or-later, the flag icons under their own file | `licenses\GPL-3.0.txt`, `resources\icons\flags\LICENSE` |
| Third-party code PCSX2's sources bundle; some of it is built into the two cores: fmt, Dear ImGui, xbyak, Zydis and Zycore, vixl, cpuinfo, SimpleIni, fast_float, libchdr, the LZMA SDK, RapidJSON, the Vulkan headers, Vulkan Memory Allocator, D3D12 Memory Allocator, libzip, rcheevos, WIL, SoundTouch, cubeb | inside the DLLs | MIT, BSD, Apache-2.0, LGPL-2.1 (SoundTouch), ISC (cubeb), public domain (LZMA SDK) | one file each in `licenses\` |
| SDL 3 | `SDL3.dll` | zlib | `licenses\SDL3.txt` |
| zlib | `z.dll` | zlib | `licenses\zlib.txt` |
| libjpeg-turbo | `jpeg62.dll` | IJG, BSD-3-Clause, zlib | `licenses\libjpeg-turbo.md` |
| PromptFont | `resources\fonts\promptfont.otf` | SIL Open Font License 1.1 | `resources\fonts\promptfont-license` |
| Twemoji (Mozilla's font build) | `resources\fonts\Twemoji.Mozilla.ttf` | CC-BY 4.0 | `resources\fonts\Twemoji.Mozilla-license` |
| Roboto and Roboto Mono | `resources\fonts\Roboto*.ttf` | Apache-2.0 | `resources\fonts\Roboto-Regular-copyright` |
| Font Awesome Free | `resources\fonts\fa-solid-900.ttf` | SIL Open Font License 1.1 | `licenses\Font-Awesome-Free.txt` |
| FreeType, HarfBuzz, libwebp | `freetype`, `harfbuzz`, `libwebp`, `libsharpyuv` | as above | `licenses\FreeType-FTL.txt`, `HarfBuzz.txt`, `libwebp.txt` |
| libpng | `libpng16.dll` | PNG Reference Library License 2 | `licenses\libpng.txt` |
| LZ4 | `lz4.dll` | BSD-2-Clause | `licenses\LZ4.txt` |
| Zstandard | `zstd.dll` | BSD-3-Clause | `licenses\Zstandard.txt` |
| PlutoSVG and PlutoVG | `plutosvg`, `plutovg` | MIT | `licenses\PlutoSVG.txt`, `licenses\PlutoVG.txt` |
| Rapid YAML | `ryml.dll` | MIT | `licenses\Rapid-YAML.txt` |
| shaderc, with glslang and SPIRV-Tools | `shaderc_shared.dll` | Apache-2.0; glslang under its own set of terms (BSD, MIT, Apache-2.0 and others, all in its file) | `licenses\shaderc.txt`, `glslang.txt`, `SPIRV-Tools.txt` |
| SDL game controller database | `resources\game_controller_db.txt` | zlib | named in the file itself |

### The recompiler and the generators (`bin\`, `third_party\`)

| Part | Licence | Text |
|---|---|---|
| PS2Recomp's recompiler (`bin\ps2_recomp.exe`) | GPL-3.0 | `LICENSE` |
| ELFIO, toml11, fmt, rabbitizer, linked into it | MIT | `licenses\ELFIO.txt`, `toml11.txt`, `fmt.txt`, `rabbitizer.txt` |
| libdwarf, linked into it | LGPL-2.1 | `licenses\libdwarf.txt`, `licenses\LGPL-2.1.txt` |
| The vertex-program generators (`third_party\vu1_codegen`, and `vu0_codegen` in two of the games) | GPL | `COPYING` and `UPSTREAM.md` beside each |
| Quick Menu fonts (Barlow Condensed, Share Tech Mono) | SIL Open Font License 1.1 | `third_party\quickmenu_assets\fonts\*\OFL.txt` |
| Quick Menu sound (Kenney's Interface Sounds) | CC0 | `third_party\quickmenu_assets\sounds\LICENSE.txt` |
| The gun shown in the player's hand in VR: "Namco Arcade Gun" by Martoscar (https://sketchfab.com/3d-models/namco-arcade-gun-15fbd5b9add94a34b5c21746e3dd32be), converted to the port's own mesh format | CC BY 4.0 | `third_party\quickmenu_assets\vr\CREDITS.txt` |
| OpenXR headers by The Khronos Group, compiled into the port for Play in VR | Apache-2.0 or MIT | `shared\openxr\LICENSE` |

## Shared by the three games (`shared\`)

| Part | Licence | Text |
|---|---|---|
| LLVM 22.1.3 (clang-cl, lld-link and clang's headers), builds each game's code once | Apache-2.0 with LLVM exceptions | `shared\llvm\LICENSE.TXT` |
| Python 3.15 (embedded), runs the install scripts | Python Software Foundation License | `shared\python\LICENSE.txt` |
| OpenXR loader 1.1.65 by The Khronos Group (`shared\openxr\openxr_loader.dll`), speaks to a VR headset's software for Play in VR | Apache-2.0 or MIT | `shared\openxr\LICENSE` |

## The Linux archive only (`crisis-launcher.sh`, `icons/`, `proton/`)

The Linux archive carries everything above, a start file, and the Proton it runs the launcher and the games on.

| Part | Licence | Text |
|---|---|---|
| The start file (`crisis-launcher.sh`) and the icons (`icons/`) | GPL-3.0 | `LICENSE` |
| GE-Proton10-34 (`proton/`), unchanged, as released at https://github.com/GloriousEggroll/proton-ge-custom (release `GE-Proton10-34`); a build of Valve's Proton | BSD-3-Clause (Proton itself) | `proton/LICENSE` |
| What Proton carries: Wine (LGPL-2.1), DXVK (zlib/libpng), vkd3d-proton (LGPL-2.1), wine-mono (MIT, with parts under their own terms), wine-gecko (MPL-2.0), and the other parts its licence file names | each its own | `proton/LICENSE`, which names every part, its licence and where its source is |
| Proton's fonts | SIL Open Font License 1.1 | `proton/LICENSE.OFL` |
| The AV1 patent licence that comes with Proton | Alliance for Open Media Patent License 1.0 | `proton/PATENTS.AV1` |

The source of that Proton build, with the source of every part in it, is at the address above under the same release
name.
