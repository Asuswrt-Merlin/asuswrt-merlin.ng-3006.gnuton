# Asuswrt 6 skin progress screenshots

Side-by-side before/after captures for the Asuswrt 6 light skin and the Black
surface fixes. Each image is a labelled composite of the same page rendered by
`tools/webui-preview/preview.py --shot` with profile `rt-be82u`, theme `wrt6`
(or `wrt6-dark` for `black-aidisk.jpg`) and the same 1280px-wide viewport.

Regenerate the source captures with:

```sh
python3 tools/webui-preview/preview.py --profile rt-be82u --theme wrt6 \
  --out /tmp/wrt6-after --shot /index.asp /Advanced_OperationMode_Content.asp \
  /Advanced_GWStaticRoute_Content.asp /AdaptiveQoS_TrafficLimiter.asp \
  /aidisk.asp /Advanced_AiDisk_NFS.asp /Advanced_Smart_Home_IFTTT.asp \
  /Captive_Portal.asp /GameBoost.asp /GearAccelerator.asp \
  /AdaptiveQoS_ROG.asp /Main_Spectrum_Content.asp /SDN/sdn.html \
  /Advanced_WTFast_Content.asp /Advanced_Smart_Home_Alexa.asp
```

The black `aidisk` capture uses `--theme wrt6-dark` and `/aidisk.asp`.

Follow-up captures for the content gutter, GameBoost/Gear Accelerator canvas
and Traffic Analyzer/card fixes are in [`round2/`](round2/).

The UI4-inspired refresh (left-bar menu, outline secondary actions, separated
table headers, fields/checkboxes, 8px controls and flat login cards) is in
[`round3/`](round3/).
