# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Version 3 Custom NN frames as the host receives them (the frame, then zeros up to 1024 x H), for
# nn/pytest-custom-nn-frames.py and nn/pytest-custom-nn-record.py; tests that need one skip when it couldn't be downloaded:
# - v3_01, v3_04: from FW's frame writer run on a host, so tensor data is a test pattern (see pytest-custom-nn-frames.py);
#   model id 42 with six s16 outputs, and model id 7 with three outputs in DSP order (index 2, 0, 1)
# - d585_damo_yolo: recorded on a D585 with DAMO-YOLO in slot 2: real inference output, model id 0
set( Custom_NN_Frames_URL ${TEST_DATA_BASE_URL}/custom-nn-frames )
dl_file( ${Custom_NN_Frames_URL} nn v3_01_ok_model_id_42_1024x313.bin 649b456ee1b5c3c5a9e6bd28f1865e7269d82042 )
dl_file( ${Custom_NN_Frames_URL} nn v3_04_ok_small_unaligned_1024x1.bin ee97f63b8a1c847be902abcd6e7a051e7ed6cb7d )
dl_file( ${Custom_NN_Frames_URL} nn d585_damo_yolo_1024x313.bin e547df03634d9acb53ebe24d07d303329bd0527c )
