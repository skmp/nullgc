# mkgcm

Builds a GameCube disc image (`.iso`, gcm layout) from a DOL, so the launcher can list a DOL and nullGC can boot it
with `--disc`. Python 3.9, stdlib only:

    python3 -I tools/mkgcm/mkgcm.py [--id N01E00] [--name text] [--pal] in.dol out.iso
    python3 -I tools/mkgcm/mkgcm.py --batch outdir a.dol b.dol ...      (ids N01E00, N02E00, ...; names from the files)

The image:

| Offset | What |
|---|---|
| 0x0 | header: id, the name at 0x20, magic 0xC2339F3D at 0x1C, the DOL and FST offsets at 0x420 |
| 0x440 | bi2, 0x2000 bytes, region at 0x18 (1 America, 2 Europe with `--pal`) |
| 0x2440 | apploader: a 0x20 byte header (date, entry 0x81200000, size, trailer 0), then `apploader.bin` |
| next | an FST with the root only |
| next | the DOL, re-laid so that each section's disc offset is its address mod 32 |

**Apploader** (`apploader.S`, ours, MIT): written from the interface nullGC's IPL HLE drives (`src/gc/bootrom/boot.cpp`);
no Nintendo or GPL apploader code. `main` asks for the header word at 0x420, the DOL header, clears the bss (as nullGC's DOL
loader does: SDK DOLs list `.sdata` inside it) and flushes it, then reads each section. The reads are 32-byte aligned at both
ends: the DMA rounds the length up to 32 bytes. That's why the re-layout puts offset = address mod 32 and refuses two
sections in one 32-byte line. `close` invalidates the icache over the text sections and returns the DOL's entry.
`apploader.bin` is committed; `build-apploader.sh` rebuilds it with a clang that has the powerpc target
(`--target=powerpc-unknown-eabi`, llvm-objcopy; position independent, no relocations), and `test_mkgcm.py` checks the
committed blob is that build.

**In nullGC** a program booted from its image runs as from the DOL, later: the disc reads take DVD time (cube_tex shows
the DOL's frames 24 fields later, 3D_Light1 35). `hb_cube_tex_iso` and `hb_3D_Light1_iso` check the DOL's field 29/30
CRCs show up. One of cube_tex's 50 compared fields differs (the frame timing in the field moves with the start).

**Not verified on a real GameCube or Wii:** the data cache over the DMA'd sections is not invalidated (only bss is flushed
and the text icache invalidated).
