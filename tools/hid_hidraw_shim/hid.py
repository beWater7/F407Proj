"""Force pyOCD to use Linux hidraw (works with /dev/hidraw* udev rules).

``hidraw`` here is the sibling module, not the PyPI package of the same name.
"""
import hidraw as _hidraw
import sys

sys.modules[__name__] = _hidraw
