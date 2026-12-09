# Asuswrt 6 UI4 refresh captures

Side-by-side before/after captures for the UI4-inspired refresh of the Asuswrt 6
and Asuswrt 6 Black skins:

- flat neutral shell with separate rail, canvas and card layers;
- left accent bar and tinted row for the active menu item;
- outline secondary buttons with a solid Apply action;
- 34px fields with a grey fill and a custom chevron;
- 16px rounded checkboxes and blue radios;
- `#D2D2D2` / `#313131` section bands and real table-header separators;
- 12px cards, 8px controls and solid 2px focus rings;
- blue/cyan chart bars and clean login cards.

Each image is a labelled composite of the same page rendered by
`tools/webui-preview/preview.py` with profile `rt-be82u` at 1280x900. The
left-hand screenshot is the state before the refresh; the right-hand screenshot
is the current branch.

| Page | Image |
|---|---|
| Dashboard - light | `dashboard-light.jpg` |
| Dashboard - Asuswrt 6 Black | `dashboard-black.jpg` |
| Wireless settings - light | `wireless-light.jpg` |
| Wireless settings - Asuswrt 6 Black | `wireless-black.jpg` |
| Administration - System - light | `system-light.jpg` |
| Dense table headers - light | `table-light.jpg` |
| Dense table headers - Asuswrt 6 Black | `table-black.jpg` |
| Login - light | `login-light.jpg` |
| Login - Asuswrt 6 Black | `login-black.jpg` |

Regenerate the source captures with:

```sh
python3 tools/webui-preview/preview.py --profile rt-be82u --theme wrt6 \
  --window-size 1280,900 --out /tmp/wrt6-after \
  --shot /index.asp /Advanced_Wireless_Content.asp \
  /Advanced_System_Content.asp /TrafficAnalyzer_Statistic.asp \
  /Advanced_PortTrigger_Content.asp /Main_Login.asp

python3 tools/webui-preview/preview.py --profile rt-be82u --theme wrt6-dark \
  --window-size 1280,900 --out /tmp/wrt6-after-black \
  --shot /index.asp /Advanced_Wireless_Content.asp \
  /Advanced_System_Content.asp /TrafficAnalyzer_Statistic.asp \
  /Advanced_PortTrigger_Content.asp /Main_Login.asp
```
