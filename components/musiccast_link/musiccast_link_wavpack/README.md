# WavPack decoder (vendored)

Decode-only subset of [WavPack](https://github.com/dbry/WavPack) at commit
`9ea2845453c8fc21c84c1ebf0468f238c2cc4872`, BSD-3-Clause (see `COPYING`).
Only the files `WavpackOpenRawDecoder()` needs are included. One change:
`src/wavpack_local.h` defines `NO_TAGS` (no APEv2/ID3 tag reading).
`musiccast_link` registers this folder as an ESP-IDF component.
