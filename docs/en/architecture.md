# Architecture

[日本語](../architecture.md) · **English** · [Русский](../ru/architecture.md)

| Component | Responsibility |
| --- | --- |
| [adw_io](../../src/io) | Reads candump text and DBC definitions, writes exports and preserves source line numbers. |
| [adw_core](../../src/core) | Represents CAN frames and timestamps. Decodes DBC signals and computes traffic statistics, time series and threshold events. |
| [adw_application](../../src/application) | Manages import, cancellation, background work and the current pair of recordings. |
| [adw_desktop](../../src/desktop) | Provides Qt Widgets windows, table models, plots, frame navigation and translation catalogs. |

A frame index is meaningful within its recording snapshot. A plotted point therefore keeps its link to the source when a filter changes. During drive comparison, each side resolves frame indices against its own recording.

Timestamps are stored as integer nanoseconds. Subtracting nearby timestamps as integers preserves the interval even when converting each absolute timestamp to floating point would round away the difference.

[Public headers](../../include/adw) · [Tests](../../tests) · [Build instructions](development.md)
