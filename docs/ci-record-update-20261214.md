# CI porting-record update, 2026-12-14

The shared `porting-record` check (UniXNU `scripts/porting-record.py`) requires that every
non-Markdown file changed in a push belongs to an area of `porting.toml` and that each owning
area changes its `findings` or `evidence` in the same push.

Many dated areas of this record list broad paths such as `profiles/enuma/profile.json`,
`profiles/enuma/package.py`, `package/**` or `candidates/bootprogress-live-banner-20261128/live-banner.inc`.
Any later change to those files therefore matches all of them. The repository already handles this
case with a source evidence entry that states the overlap (for example the `cellular` note about
`package/EnumaKeyStoreProbe.cpp`). This update follows the same convention:

- Areas whose subject actually changed (`network`, `audio`, `cellular`, `gpu`, `power`) received a
  descriptive source evidence entry with the commit.
- Areas that only match through a broad path received an overlap note. Their findings are unchanged.
- `package/wifi/**` was added to `network`, and `package/audio/**` to `audio`.

The new Wi-Fi, audio and baseband stacks are host-verified only (ASan and UBSan) and are not yet part
of the kernel build. No area status was promoted.
