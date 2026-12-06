# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#
# Run with python protobuf (tested with 3.12): python golden-pose-reports.py > golden.inc
# Replace these with the reports of the firmware encoder test once it sends format version 1.
# Generates golden tracker pose reports with the standard protobuf runtime (independent of the SDK decoder).
# The schema is the firmware TrackerPose v1 message plus "future" fields/enum values to check the compatibility rules.
import struct, zlib, sys
from google.protobuf import descriptor_pb2, descriptor_pool, message_factory

F = descriptor_pb2.FieldDescriptorProto
fdp = descriptor_pb2.FileDescriptorProto(name='tracker_pose_test.proto', package='realsense.tracker.v1', syntax='proto3')

def msg(name, fields):
    m = fdp.message_type.add(name=name)
    for (n, num, typ, label, tname) in fields:
        f = m.field.add(name=n, number=num, type=typ, label=label or F.LABEL_OPTIONAL)
        if tname:
            f.type_name = tname
        if label == F.LABEL_REPEATED:
            f.options.packed = True

def enum(name, values):
    e = fdp.enum_type.add(name=name)
    for n, v in values:
        e.value.add(name=n, number=v)

msg('Vec3', [(c, i + 1, F.TYPE_FLOAT, None, None) for i, c in enumerate('xyz')])
msg('Quaternion', [(c, i + 1, F.TYPE_FLOAT, None, None) for i, c in enumerate('xyzw')])
# enums with one future value each (99) to test the unknown-enum rule
enum('TrackerState', [('S_UNSPECIFIED', 0), ('S_INACTIVE', 1), ('S_DYN', 2), ('S_RUNNING', 3), ('S_INERTIAL', 4), ('S_FUTURE', 99)])
enum('TrackerConfidence', [('C_UNSPECIFIED', 0), ('C_NONE', 1), ('C_LOW', 2), ('C_MEDIUM', 3), ('C_HIGH', 4), ('C_FUTURE', 99)])
enum('TrackerError', [('E_UNSPECIFIED', 0), ('E_VISION', 1), ('E_SPEED', 2), ('E_OTHER', 3), ('E_FUTURE', 99)])
R = F.LABEL_REPEATED
msg('TrackerPose', [
    ('timestamp_us', 1, F.TYPE_UINT64, None, None),
    ('state', 2, F.TYPE_ENUM, None, '.realsense.tracker.v1.TrackerState'),
    ('confidence', 3, F.TYPE_ENUM, None, '.realsense.tracker.v1.TrackerConfidence'),
    ('error', 4, F.TYPE_ENUM, None, '.realsense.tracker.v1.TrackerError'),
    ('covariance_valid', 5, F.TYPE_BOOL, None, None),
    ('reset_count', 6, F.TYPE_UINT32, None, None),
    ('translation', 7, F.TYPE_MESSAGE, None, '.realsense.tracker.v1.Vec3'),
    ('rotation', 8, F.TYPE_MESSAGE, None, '.realsense.tracker.v1.Quaternion'),
    ('velocity', 9, F.TYPE_MESSAGE, None, '.realsense.tracker.v1.Vec3'),
    ('angular_velocity', 10, F.TYPE_MESSAGE, None, '.realsense.tracker.v1.Vec3'),
    ('pose_covariance', 11, F.TYPE_FLOAT, R, None),
    # future fields, unknown to a v1 host: every wire type
    ('future_varint', 12, F.TYPE_UINT64, None, None),
    ('future_fixed64', 13, F.TYPE_FIXED64, None, None),
    ('future_vec', 14, F.TYPE_MESSAGE, None, '.realsense.tracker.v1.Vec3'),
    ('future_fixed32', 15, F.TYPE_FIXED32, None, None),
    ('future_floats', 1000, F.TYPE_FLOAT, R, None),
])
pool = descriptor_pool.DescriptorPool()
pool.Add(fdp)
TrackerPose = message_factory.MessageFactory(pool).GetPrototype(pool.FindMessageTypeByName('realsense.tracker.v1.TrackerPose'))

def report(m, seq, size=224, crc=True):
    body = m.SerializeToString()
    hdr = struct.pack('<BBHII', 4, 1, len(body) | (0x8000 if crc else 0), seq, zlib.crc32(body) & 0xffffffff if crc else 0)
    r = hdr + body
    assert len(r) <= size, len(r)
    return r + bytes(size - len(r)), len(r)

def setv(v, vals):
    for c, x in zip('xyzw', vals):
        setattr(v, c, x)

cases = []
# 1. full pose, RUNNING, covariance 0.01 * (k+1)
m = TrackerPose(timestamp_us=123456789012, state=3, confidence=4, error=0, covariance_valid=True, reset_count=2)
setv(m.translation, (1.0, 2.0, 3.0))
# 90 deg around ROS z (yaw left): q = (0, 0, sin45, cos45)
setv(m.rotation, (0.0, 0.0, 0.70710678, 0.70710678))
setv(m.velocity, (0.5, -0.25, 0.125))
setv(m.angular_velocity, (0.1, 0.2, -0.3))
m.pose_covariance.extend([0.01 * (k + 1) for k in range(21)])
cases.append(('full', report(m, 7)))
# 2. state-only (not RUNNING): identity, NONE, no covariance
m = TrackerPose(timestamp_us=1000, state=2, confidence=1)
m.rotation.w = 1.0
cases.append(('state_only', report(m, 0)))
# 3. -0.0 is sent, zero floats omitted, error SPEED, inertial only, max timestamp and reset count
m = TrackerPose(timestamp_us=2**64 - 1, state=4, confidence=2, error=2, reset_count=2**32 - 1)
setv(m.translation, (-0.0, 0.0, 4.0))
m.rotation.w = 1.0
cases.append(('negzero_max', report(m, 0xFFFFFFFF)))
# 4. future fields and enum values: decoder must skip / map them
m = TrackerPose(timestamp_us=42, state=99, confidence=99, error=99, future_varint=2**40, future_fixed64=7,
                future_fixed32=9)
setv(m.translation, (1.0, 0.0, 0.0))
m.rotation.w = 1.0
setv(m.future_vec, (1.0, 2.0, 3.0))
m.future_floats.extend([1.0, 2.0])
cases.append(('future_fields', report(m, 5)))
# 5. longer report than 224 B and no CRC flag
m = TrackerPose(timestamp_us=5, state=1, confidence=1)
m.rotation.w = 1.0
cases.append(('long_no_crc', report(m, 3, size=300, crc=False)))

for name, (r, used) in cases:
    print('// %s' % name)
    print('static const std::vector< uint8_t > GOLDEN_%s = {' % name.upper())
    body = r[:used]
    for i in range(0, len(body), 16):
        print('    ' + ', '.join('0x%02x' % b for b in body[i:i + 16]) + ',')
    print('};  // %d B, padded with zeros to %d B' % (len(body), len(r)))
    print('static constexpr size_t GOLDEN_%s_SIZE = %d;' % (name.upper(), len(r)))
