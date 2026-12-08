# Dependency provenance

The build downloads nlohmann/json **3.12.0** into project `tmp/deps/` and checks the publisher's SHA-256 before compilation. It does not vendor Windows binaries.

- [Release and published digest](https://github.com/nlohmann/json/releases/tag/v3.12.0)
- [Pinned header](https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp)
- SHA-256: `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63`
- License: MIT. The downloaded header names it by an SPDX line only, so the full text is kept here as [licenses/nlohmann-json-MIT.txt](licenses/nlohmann-json-MIT.txt), the `LICENSE.MIT` of the v3.12.0 tag unchanged (SHA-256 `46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603`). The header is compiled into the executables, so the package script puts this text into every package as `THIRD-PARTY-NOTICES.txt`.

There is no automatic dependency version upgrade.
