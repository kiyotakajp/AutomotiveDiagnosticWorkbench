# Automotive Diagnostic Workbench

[日本語](../../README.md) · **English** · [Русский](../ru/README.md)

ADW is a Windows application for analysing recorded vehicle CAN traffic offline. To find when the steering wheel started turning, plot the steering angle, select a point and inspect the bytes in the frame that produced it. The application is built with C++20 and Qt 6 Widgets.

![The English interface showing seven CAN frames and a steering-angle plot, with frame 3 selected at 5°](../steering-demo.png)

## Try it with seven frames

**At which frame did the steering angle first reach 5° and stay at or above that threshold for 100 ms?** You can answer this with the bundled sample files, without a vehicle or CAN adapter.

1. Choose **Open Log**, open the [sample capture](../../samples/steering-demo.candump) and select the first frame.
2. Choose **Load DBC…**, open the [signal definitions](../../samples/steering-demo.dbc) and select **Bind to can0**. In **Signal Inspector**, choose `SteeringAngle` and click **Plot signal**.
3. Open **Threshold events…**. Set the direction to **Rising**, the threshold to `5`, the re-arm margin (hysteresis) to `1` and **Dwell (ns)** to `100000000`. Click **Find events**.
4. Select the single result. **Show crossing frame** opens frame 3 at 5°. **Show confirmation frame** opens frame 4 at 8°. Their timestamps are 1.2 s and 1.3 s, or 0.2 s and 0.3 s after the first frame.

The first two bytes in frame 3 are `32 00`. The DBC defines a signed 16-bit little-endian value, so the raw reading is 50. At 0.1° per count, that gives **5°**.

## What you can investigate

| Engineering question | What ADW shows |
| --- | --- |
| Which CAN IDs were recorded? | Import a Classical CAN candump log, filter the full recording, view statistics by bus and ID, and export the full log or selected frames. |
| When did a signal change? | Decode signals using a DBC, plot several signals together, zoom in and select a point to inspect its source frame. A decoding gap breaks the line. |
| How do two drives differ? | Compare frame groups across two recordings and open the corresponding frames on either side. |
| What happened during a gap? | Measure the time between two frames and count the frames recorded in between. Inspect receive-socket drop notifications when the logger recorded them. |
| Which workflows are multilingual? | The monitor, DBC-to-plot workflow, statistics, drive comparison, interval measurement, threshold search and import diagnostics are available in Japanese, English and Russian. |

## Checks against vehicle recordings

On two separate drives of a **2017 Toyota RAV4 Platinum**, ADW was checked against all four wheel speeds and the brake-applied flag. In one excerpt the brake flag changed from 0 to 1 three times. In the other it stayed at 0. These observations describe the recorded signal. Establishing the cause of vehicle behaviour requires further evidence. [Toyota recording provenance · comma2k19](https://github.com/commaai/comma2k19/blob/4c7f1a6e1957745beadc1def0e7225f559b09a2a/README.md)

On a **Chevrolet Bolt EUV** recording, a steering-angle signal produced 5,999 samples with no gaps. The third frame used for verification had a raw reading of −7 and a physical value of −0.4375°. The repository includes hand-written sample data for the walkthrough. [Bolt recording source](https://huggingface.co/datasets/commaai/commaCarSegments) · [DBC profile](https://github.com/commaai/opendbc/blob/79ddcc7bb72d557fc5b20d038c0fad9c9d423446/opendbc/dbc/generator/gm/gm_global_a_powertrain.dbc)

## Build and explore

On Windows 11 x64, install CMake 3.25 or newer, Ninja and Qt 6.12.0 with its matching MinGW-w64 15.1.0 toolchain. Run this in PowerShell from the repository root.

```powershell
.\scripts\build.ps1 -Configuration Release -Run
```

[Build and tests](development.md) · [Architecture](architecture.md) · [Roadmap](roadmap.md) · [Sample files](samples.md)

The public source snapshot corresponds to validated development revision `295e345c74508c4a28371076408667cfa10fcc21`. The application works with files today. Acceptance testing of the Windows distribution remains open. Chassis replay and a receive-only CAN adapter are planned.
