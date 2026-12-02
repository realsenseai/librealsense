# Custom NN frames for `test-protocol.cpp`

CMake downloads these from the unit-test data (`${TEST_DATA_BASE_URL}/custom-nn-frames`, see `nn/CMakeLists.txt`) into `<build>/unit-tests/nn`, and checks each one's SHA-1. Every other frame the test needs is built in the test.

| File | Bytes | SHA-1 | What it is |
|---|---|---|---|
| `v3_01_ok_model_id_42_1024x313.bin` | 320,512 | `649b456e…` | The FW's own frame writer, version 3, `model_id` 42. Six s16 outputs at 128, 15,104, 15,552, 75,136, 76,608 and 314,624 |
| `v3_04_ok_small_unaligned_1024x1.bin` | 1,024 | `ee97f63b…` | The FW's writer, `model_id` 7. Outputs in DSP order (index 2, 0, 1) of 6, 130 and 64 B at 128, 256 and 512 |
| `d585_damo_yolo_1024x313.bin` | 320,512 | `e547df03…` | Recorded on a D585 Prototype (image c6, 7.62.47502.18590), DAMO-YOLO in slot 2: real inference output, `model_id` 0, generation 0xD3B4048D, outputs of 14,872, 338, 59,488, 1,352, 237,952 and 5,408 B |

The writer files are what the host receives on USB: the frame, then zeros up to 1024 × H. They come from the FW's own frame writer, run on a host, so their tensor bytes are a test pattern: byte k of output i's data is (i × 37 + k) mod 256. Their `model_generation` is the test value 0x1234ABCD, `timestamp_ms` 123456.789 and `source_frame_id` = 136 + `frame_id`. The host writer pads each tensor's `size` to 64 bytes, which FW confirmed is a bug, so the test checks their offsets and data but not their sizes; the recorded frame has the real sizes. FW's own parser and an independent reading of every field agree on both writer files.
