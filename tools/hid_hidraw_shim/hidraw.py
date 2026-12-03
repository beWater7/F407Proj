"""hidapi-shaped access to Linux /dev/hidraw for pyOCD.

pyOCD does ``import hid``. ``hid.py`` in this directory publishes this module
under that name. The PyPI ``hidraw`` package is a Python 2 C extension and
does not build on Python 3.14; this file is the replacement.

Only the calls pyOCD's hidapi backend actually makes are implemented:
``enumerate``, ``device(path=...)``, ``get_report_descriptor``, ``read``,
``write``, ``close``. pyOCD prefixes every OUT report with a 0 report number.
Linux hidraw ``write()`` already treats that first byte as the report number
and drops it before the interrupt transfer, so this module must pass the
buffer through unchanged. Stripping here would also drop ``DAP_Info`` (0x00).
"""

import glob
import os


def _read_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read().strip()
    except OSError:
        return ""


def _usb_identity(hid_sysfs):
    """Walk up from a hid device until the USB device node (idVendor)."""
    cur = hid_sysfs
    for _ in range(8):
        parent = os.path.dirname(cur)
        if parent == cur:
            break
        if os.path.isfile(os.path.join(parent, "idVendor")):
            vid = _read_text(os.path.join(parent, "idVendor"))
            pid = _read_text(os.path.join(parent, "idProduct"))
            if not vid or not pid:
                return None
            return (
                int(vid, 16),
                int(pid, 16),
                _read_text(os.path.join(parent, "manufacturer")),
                _read_text(os.path.join(parent, "product")),
                _read_text(os.path.join(parent, "serial")),
            )
        cur = parent
    return None


def _uevent(hid_sysfs):
    info = {}
    text = _read_text(os.path.join(hid_sysfs, "uevent"))
    for line in text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            info[key] = value
    return info


def enumerate(vendor_id=0, product_id=0):
    """Return hidraw nodes pyOCD can match. USB identity comes from sysfs."""
    found = []
    for node in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        name = os.path.basename(node)
        hid_sysfs = os.path.realpath(os.path.join(node, "device"))
        ident = _usb_identity(hid_sysfs)
        if ident is None:
            continue
        vid, pid, manufacturer, product, serial = ident
        if vendor_id and vid != vendor_id:
            continue
        if product_id and pid != product_id:
            continue
        uevent = _uevent(hid_sysfs)
        if not product:
            product = uevent.get("HID_NAME", "")
        if not serial:
            serial = uevent.get("HID_UNIQ", "")
        found.append({
            "vendor_id": vid,
            "product_id": pid,
            "path": "/dev/" + name,
            "manufacturer_string": manufacturer,
            "product_string": product,
            "serial_number": serial,
            "usage_page": 0,
        })
    return found


class device:
    """One open /dev/hidraw node. Constructing it opens the node."""

    def __init__(self, vendor_id=0, product_id=0, path=None, serial_number=None):
        del vendor_id, product_id, serial_number
        if isinstance(path, bytes):
            path = path.decode()
        self.path = None
        self._fd = None
        if path:
            self.open_path(path)

    def open_path(self, path):
        if isinstance(path, bytes):
            path = path.decode()
        if not path:
            raise OSError("hidraw open needs a device path")
        self.close()
        self.path = path
        try:
            self._fd = os.open(path, os.O_RDWR)
        except OSError as exc:
            self.path = None
            self._fd = None
            raise OSError("unable to open %s: %s" % (path, exc)) from exc

    def get_report_descriptor(self):
        name = os.path.basename(self.path)
        desc = "/sys/class/hidraw/%s/device/report_descriptor" % name
        with open(desc, "rb") as fh:
            return fh.read()

    def write(self, data):
        buf = bytes(data)
        if len(buf) < 2:
            raise OSError("hidraw write needs a report number plus at least one data byte")
        return os.write(self._fd, buf)

    def read(self, size, timeout_ms=None):
        del timeout_ms
        return list(os.read(self._fd, size))

    def close(self):
        fd = getattr(self, "_fd", None)
        if fd is None:
            return
        self._fd = None
        os.close(fd)
