# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Float-tolerant, order-independent JSON equality comparison.

Pure helper extracted from rspy.test so pytest tests can use it without
pulling in the legacy rspy.test framework.
"""


def check_equal_jsons(json1, json2, epsilon=1e-6, path="root"):
    """Compare two JSON-like objects with float tolerance and ignoring field order.

    Returns True if equal within tolerance, False otherwise. Mismatches are
    printed to stdout with a path indicator for debugging.

    :param json1: The actual JSON object.
    :param json2: The expected JSON object.
    :param epsilon: The tolerance for float comparison.
    :param path: The current path in the JSON structure for logging mismatches.
    """
    return _compare(json1, json2, epsilon, path, log=True)


def _compare(json1, json2, epsilon, path, log):
    def log_difference(p, j1, j2):
        if not log:
            return
        print(f"Mismatch at {p}:")
        print(f"        left  : {j1}")
        print(f"        right : {j2}")

    if isinstance(json1, dict) and isinstance(json2, dict):
        if set(json1.keys()) != set(json2.keys()):
            log_difference(path, json1, json2)
            return False
        for key in json1:
            if not _compare(json1[key], json2[key], epsilon, f"{path}.{key}", log):
                return False

    elif isinstance(json1, list) and isinstance(json2, list):
        if len(json1) != len(json2):
            log_difference(path, json1, json2)
            return False
        unmatched = list(json2)
        for i, item1 in enumerate(json1):
            for j, item2 in enumerate(unmatched):
                if _compare(item1, item2, epsilon, path, log=False):  # a failed candidate is not a mismatch
                    del unmatched[j]
                    break
            else:
                log_difference(f"{path}[{i}]", item1, unmatched)
                return False

    elif isinstance(json1, float) and isinstance(json2, float):
        if abs(json1 - json2) > epsilon:
            log_difference(path, json1, json2)
            return False

    elif json1 != json2:
        log_difference(path, json1, json2)
        return False

    return True
