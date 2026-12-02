# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# for nn/test-custom-nn-frame.cpp: Custom NN frames from the FW's writer and from a D585 (see nn/custom-nn-frames.md)
set( Custom_NN_Frames_URL ${TEST_DATA_BASE_URL}/custom-nn-frames )
dl_file( ${Custom_NN_Frames_URL} nn v3_01_ok_model_id_42_1024x313.bin 649b456ee1b5c3c5a9e6bd28f1865e7269d82042 )
dl_file( ${Custom_NN_Frames_URL} nn v3_04_ok_small_unaligned_1024x1.bin ee97f63b8a1c847be902abcd6e7a051e7ed6cb7d )
dl_file( ${Custom_NN_Frames_URL} nn d585_damo_yolo_1024x313.bin e547df03634d9acb53ebe24d07d303329bd0527c )
