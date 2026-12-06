# Sample data

[日本語](../../samples/README.md) · **English** · [Русский](../ru/samples.md)

These files were written by hand for ADW tests. Their timestamps, CAN IDs and payload bytes are synthetic. Use them to exercise the parser, analysis and export workflows or to learn the interface.

| File | What to look for |
| --- | --- |
| [classical-synthetic.candump](../../samples/classical-synthetic.candump) | Four frames covering 11-bit and 29-bit IDs, the same numeric ID on different interfaces, empty and full payloads, and microsecond and nanosecond timestamps. |
| [rejected-synthetic.candump](../../samples/rejected-synthetic.candump) | Lines 1–3 contain CAN FD, RTR and error frames. Lines 4–7 contain an invalid ID, an odd number of hex digits, a blank line and invalid timestamp precision. Line 8 is valid. |
| [traffic-analysis.candump](../../samples/traffic-analysis.candump) | Five frames in three groups for checking filters and statistics. |
| [can-export.candump](../../samples/can-export.candump) | Five lines of reference output for re-import, including a 1 ns difference, standard and extended IDs with the same numeric value and a timestamp at its upper limit. |
| [steering-demo.candump](../../samples/steering-demo.candump) and [steering-demo.dbc](../../samples/steering-demo.dbc) | Seven frames and two signal definitions. The steering angle yields one threshold event with a dwell requirement. |

## Verify the steering angle

Follow the [project walkthrough](README.md) to open the sample capture and DBC. The interface is `can0` and the CAN ID is `0x321`. The successive `SteeringAngle` readings are **0°, 2°, 5°, 8°, 7°, 2°, −1°**. With a rising threshold of 5°, a re-arm margin of 1° and a dwell of 100 ms, frame 3 is the crossing and frame 4 is the confirmation.

## Synthetic drop counter

Open the [logger capture](../../samples/traffic-gaps/recorder.candump) in CAN Monitor and compare the timestamps on lines 12 and 13. Then open the [separate counter log](../../samples/traffic-gaps/recorder-counter.csv) as CSV to see what the recorder reported for that interval. Both files are synthetic fixtures for §30.

## Tests and checksums

`candump.fixtures` uses the first two files. `traffic.session` and `desktop.traffic` use the traffic fixture. `export.files`, `export.session` and `desktop.export` use the export reference. The following SHA-256 checksums apply to files with LF line endings.

```text
8b729a561e6fae5d063447507972f5e3ae6b9c94658cb8d386b3613b773420cd  classical-synthetic.candump
93ba10f64dcc78004097912faf99d4dbf02f7b1a044e49b664589ae698545164  rejected-synthetic.candump
a68ec982bbfc78b959465e452cf194b657e32b2e01cf4eb7429650b08882ffa4  traffic-analysis.candump
1d7c131306a5cc1de7423556cee690d84bb2ffd56e5e8fb133213c5639355d77  can-export.candump
b95fa09e19933ad2fc02199b1f9e8514e0e07df340d74c0c6c8ad2aed40ecb02  steering-demo.candump
964a651545fe801d0833906f77593b8f2e8a9cf4845d72102cfb43e3d28b97eb  steering-demo.dbc
```
