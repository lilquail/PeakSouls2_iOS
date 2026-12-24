# Third-party notices

The [PeakSouls license](LICENSE) applies to original project work. External dependencies and game content have separate terms.

## Source in this repository

- Sean Barrett’s [stb_vorbis](third_party/audio/stb_vorbis.c) includes MIT and public domain options at the end of the file.
- Lieff’s [minimp3](third_party/audio/minimp3.h) includes its CC0 dedication in the header.
- [Cinzel](third_party/fonts/Cinzel-OFL.txt) and [EB Garamond](third_party/fonts/EBGaramond-OFL.txt) typefaces are bundled under the SIL Open Font License 1.1.

## Dependencies installed locally

- [Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework) by NightSightProductions supplies the translator and runtime headers. See its [license and generated-code notice](https://github.com/NightSightProductions/Recomp-Framework/blob/71aa9fae79a0b9bcdca6d847e604cc7819c933ec/LICENSE). Keep generated game code and packages local.
- Igor Pavlov’s public-domain [LZMA decoder from 7-Zip 26.06](https://github.com/ip7z/7zip/blob/26.06/C/LzmaDec.c) reads SteamPipe VZip chunks. Setup checks the SHA-256 digest of each required source and header in `build/steam-lzma/`.
- The optional iPhone installer uses Valve’s Steam service and Windows client update. The user downloads the game and Steam client library directly from Valve. The repository and build tools do not redistribute those files.
- [vgmstream](https://github.com/vgmstream/vgmstream) supplies a Vorbis setup table for FSB audio. Its header credits python-fsb5 and describes the data as extracted from FMOD. Setup checks the header digest and installs it with [the upstream notice](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/COPYING) under `third_party/audio/coding/`. The table is excluded from this repository.
- [FFmpeg](https://github.com/FFmpeg/FFmpeg/tree/3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587) supplies the movie decoder. This configuration uses the LGPL 2.1 or later components. See [the player build notes](docs/SCHOLAR_MOVIE.md#building-the-player) for source and relinking instructions.
- [requirements.txt](requirements.txt) lists Python build dependencies. The movie build also uses the Zig distribution’s Darwin headers and GNU Make. Their respective licenses apply.

## Ultrawide research

The [Scholar layout helper](src/graphics/scholar_ui.h) credits the [Dark Souls II research in UltrawideFixes](https://github.com/FartmanAndBurps/UltrawideFixes/tree/main/games/dark-souls-2-sotfs). The following [notice](https://github.com/FartmanAndBurps/UltrawideFixes/blob/main/LICENSE) belongs to that project.

MIT License

Copyright (c) 2026 FartmanAndBurps

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
