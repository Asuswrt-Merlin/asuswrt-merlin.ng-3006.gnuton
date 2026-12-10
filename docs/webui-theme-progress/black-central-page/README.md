# Asuswrt 6 Black: central page surface

The Black skin used the near-black canvas for the 998px status band and the
central content column, while the banner, rail and cards used the charcoal
surface. The page looked cut out of the shell.

The status band and page column now use the shared `--wm-surface` rule in
`webui-modern-wrt6.css`, and the shell table-layout/right-spacer normalisation
lives in the shared WRT6 skin too. Light and Black therefore get the same 12px
gutter, flush page-column edge and inset rail divider. The rules stay
palette-neutral: light resolves to white, Black to `#151519`, and the Black
palette file stays palette-only.

Captures use profile `rt-be82u`, theme `wrt6-dark`, a 1280x900 viewport and
full-page rendering.

| Page | Capture |
|---|---|
| Network Map, before/after | `black-index-before-after.png` |
| Network Map, after | `black-index-after.png` |
| Wireless - General | `black-wireless-after.png` |
| Administration - System | `black-system-after.png` |
| Traffic Analyzer - Statistic | `black-traffic-analyzer-after.png` |

`black-index-before.png` is the pre-fix page surface simulated with a
`--style` override; `black-index-after.png` is the current skin.

Regenerate with:

```sh
python3 tools/webui-preview/preview.py --profile rt-be82u --theme wrt6-dark \
  --window-size 1280,900 --out /tmp/wrt6-black \
  --shot /index.asp /Advanced_Wireless_Content.asp \
  /Advanced_System_Content.asp /TrafficAnalyzer_Statistic.asp
```
