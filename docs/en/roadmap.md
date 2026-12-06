# Development roadmap

[日本語](../../ROADMAP.md) · **English** · [Русский](../ru/roadmap.md)

| Stage | Status in the public snapshot | What you can verify |
| --- | --- | --- |
| M0–M1 · Platform | Complete | Build the C++20 and Qt desktop application for Windows x64, or build the libraries and tests with Qt disabled. |
| M2–M5 · Import and selection | Complete | Import candump, inspect line diagnostics, monitor frames, filter, view statistics and reopen an exported selection. |
| M6 · From bytes to measurements | Complete | Parse a DBC, bind it to a bus and inspect the decoded signals of a selected frame. |
| M7a–M7d · Plots and events | Complete | Plot several time series, see decoding gaps, find threshold events and open the source frame. |
| M8a–M8b · Drive comparison | Complete | Compare two recordings by frame group and inspect the original frames on each side. |
| §29–35 · Japanese vehicles and recording gaps | Verified for the cases described | Two Toyota RAV4 drives cover the brake flag and four wheel speeds. Interval measurement and logger drop notifications support gap investigations. |
| §36 · Multilingual interface | In progress | The main analysis workflows are available in Japanese, English and Russian. The next step is to complete language acceptance for export. |
| Windows distribution | Acceptance open | Verify package contents and application startup on a clean Windows installation. |
| §37 · Chassis replay | Planned | Replay steering angle, four wheel speeds and the brake flag on a shared timeline. Pause and select a reading to open its source frame. The first reference vehicle is the Toyota RAV4. |
| CAN capture hardware | Future direction | The first adapter is intended for passive reception. Board selection, hardware testing and distribution are future stages. |

Steering-wheel angle and road-wheel angle are different measurements. When a recording contains only steering-wheel angle, the replay should label the road-wheel position as illustrative. Missing or stale samples should appear as unavailable.

[Project overview and walkthrough](README.md)
