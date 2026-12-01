# Streaming display bridge and actor: not on main

The explicit streaming display bridge (`pocket_stream_candidate_present` /
`_recover` / `_redraw` / `_material`) and the APP-bound streaming actor built on
it (`pocket_kasane_stream_actor_bind` / `_unbind` / `_bound` /
`_bind_material`, `pocket_kasane_present_stream_backdrop`) were written on the
branch `feat/hone-source-reduction-port` (081d28d, 95b3d3c, b280749; tip
10e1f1c, 2026-11-19) and **were never merged into main**.

d3a3b65 ("Integrate native Hone and Ayatsuri Companion firmware diagnostics")
brought over the producer (`main/ayatsuri/ayatsuri_model_stream_candidate.{c,h}`,
`CONFIG_AYATSURI_STREAM_CANDIDATE`) and the synthetic CPU probe
(`CONFIG_AYATSURI_STREAM_DEVICE_PROBE`), but not the firmware half of the bridge:
`main/pocket/pocket_stream_candidate.{c,h}`, the stream-actor entry points in
`pocket_kasane.{c,h}`, `CONFIG_AYATSURI_STREAM_DISPLAY_CANDIDATE` and
`sdkconfig.variant.ay_stream_display`. It did copy the bridge's host tests,
which therefore could not build on main (and after the pocket -> kobako rename,
f4eb867, pointed at `kobako/kobako_stream_candidate.h`, which never existed).

Those tests and the documents that described only the bridge were removed
from main. They are unchanged on the branch (with pre-rename `pocket_*` names):

| Removed from main | What it covered |
| --- | --- |
| `test_stream_display.py`, `stream_display_test.inc`, `stream_material_test.inc` | Linked the real kobako/Kasane harness (`tools/test_kobako_kasane.c`) with the bridge and actor: copied-DMA drain, failed-completion pin, recovery, READY redraw, material payload binding |
| `test_stream_occlusion_display.py`, `stream_occlusion_material_test.inc`, `stream_graph_occlusion_backend.h`, `stream_graph_actor_probe.inc` | The same actor with the occlusion graph-band material hooks |
| `STREAM_RESIDENT.md` | APP-bound actor lifetime, reset/unbind and dormancy rules |
| `STREAM_OCCLUSION_BACKEND.md` | Occlusion material hooks wired to the actor |

Porting the bridge means adding the stream-actor entry points to
`main/kobako/kobako_kasane.c` (about 120 lines on the branch, against a file
that has moved since) and bringing back the Kconfig option, the CMake block
and the variant, then restoring these tests from the branch with the rename
applied. Recover a file with, for example:

```
git show 10e1f1c:main/pocket/pocket_stream_candidate.c
git show 10e1f1c:tools/ayatsuri/provider/STREAM_RESIDENT.md
```

What remains on main and has its own host test: the producer
(`STREAM_CANDIDATE.md`, `test_stream_candidate_api.py`), the frame owner and its
payload staging (`STREAM_FRAME_OWNER.md`, `STREAM_MATERIAL.md`), and the graph
band backends under `tools/hone/native_geometry/`.
