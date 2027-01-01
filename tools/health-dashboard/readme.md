# rs-health-dashboard Tool

## Overview

Shows what a camera reports about its own health, live in the terminal: errors, FW logs and temperatures.
It works with any camera that has the health monitor API (`rs2::health_monitor`), also over SSH, and opens no stream.

```
╭─ RealSense Health ─────────────────────────────────────────────────────────────────────────╮
│ RealSense D585                                                                    2 ERRORS │
│ S/N 012345678901   FW 7.63.1.1   USB                                              00:00:41 │
├─ Channels ─────────────────────────────────────────────────────────────────────────────────┤
│ ● Errors        active         2 errors                                                    │
│ ● FW logs       active         1 log                                                       │
│ ● Temperatures  active         41 reports                                                  │
├─ Temperatures ─────────────────────────────────────────────────────────────────────────────┤
│ SoC             52 °C  ██████████▍·········  min 48  max 55      ▁▁▁▂▂▂▂▃▃▄▄▄▅▅▆▆▇▇▆▆▅▅▄▄▄ │
│ Projector       41 °C  ████████▎···········  min 41  max 41      ▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁ │
├─ Events ───────────────────────────────────────────────────────────────────────────────────┤
│ 14:03:27  ERROR         ×2 142: <name of the error>                                        │
│ 14:03:31  log warning   [thread] message                                                   │
╰────────────────────────────────────────────────────────────────────────────────────────────╯
  q quit   c clear events
```

After it stops, it prints a summary: the temperature range, and how many times each error came.

## Command Line Parameters

|Flag   |Description   |Default|
|---|---|---|
|`-s <serial-number>`|Camera to monitor|the first one with a health monitor|
|`-f <filename>`|Show the health reports of a recording, instead of a camera's||
|`-p <ms>`|Time between reports. The camera refuses a period that it does not support. New errors do not wait for it|1000|
|`--log-severity <severity>`|Lowest severity of the FW logs: `info`, `warning`, `error`, `fatal`, or `none` to turn them off|`warning`|
|`-l <path>`|HW Logger Events XML file, to show the FW logs of a camera as text and not as raw bytes. It is the file that `rs-fw-logger -l` takes||
|`-t <seconds>`|Stop after this time|until stopped|
|`--plain`|One line per message and no dashboard, e.g. to save to a file. Also used when the input or output is not a terminal||

For example, `rs-health-dashboard -t 60 > health.txt` saves one minute of messages.

## Notes

- The bar of a temperature goes from 0 to 100 °C. It does not show the limits of the camera, which the API does not give.
- A camera may have only some of the channels and temperatures. "no reports" means that the reports of a channel are overdue.
- When the camera is disconnected, the tool waits for it to come back.
- The metrics channel is not shown: the API gives only its raw bytes.
