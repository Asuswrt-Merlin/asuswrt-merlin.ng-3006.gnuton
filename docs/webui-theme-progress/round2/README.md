# Asuswrt 6 light skin: follow-up polish

Side-by-side captures for the follow-up fixes to the Asuswrt 6 light skin:

- the content column now has a consistent 12px gutter between the left menu and
  the page card;
- the content canvas uses a short neutral top tint instead of the full-height
  blue gradient that dominated short pages;
- legacy 95/98% forms and the Game Profile card fill that gutter;
- GameBoost and Gear Accelerator use solid white cards;
- the Traffic Analyzer card, chart and top-five panel stay inside the gutter.

Each image uses the same `rt-be82u` profile, `wrt6` theme and 1280x900 viewport.
The right-hand screenshot is the current branch; the left-hand screenshot is the
state before this follow-up.

| Page | Image |
|---|---|
| GameBoost | `gameboost.jpg` |
| Gear Accelerator | `gear-accelerator.jpg` |
| Traffic Analyzer | `traffic-analyzer.jpg` |
| Traffic Analyzer - Traffic Limiter | `traffic-limiter.jpg` |
| ROG QoS | `rog-qos.jpg` |
| Network Map | `network-map.jpg` |
| Administration - System | `advanced-system.jpg` |
| Game Profile | `game-profile.jpg` |
| Traffic Monitor - Daily | `traffic-monitor.jpg` |

Regenerate the source captures with:

```sh
python3 tools/webui-preview/preview.py --profile rt-be82u --theme wrt6 \
  --window-size 1280,900 --out /tmp/wrt6-after --shot /index.asp \
  /GameBoost.asp /GearAccelerator.asp /TrafficAnalyzer_Statistic.asp \
  /AdaptiveQoS_TrafficLimiter.asp /AdaptiveQoS_ROG.asp /GameProfile.asp \
  /Advanced_System_Content.asp /Main_TrafficMonitor_daily.asp
```
