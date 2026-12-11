"""pt_boards.py - the boards a release ships for, and which one an image is.

0.3.0 ships one image per board (docs/BOARDS.md). The image says which board
it is for: a marker right after its app descriptor (firmware/main/
net_port_esp.c, common/version.h PT_BOARD_MARKER_OFFSET), so the release tools
read the board from the image itself - a mixed-up build dir can never publish
the 1.8's image under the bowl's name.
"""
import os, sys

# id (version.h PT_BOARD), the maker's name, the sdkconfig fragment on top of
# sdkconfig.defaults (None = the 1.8, the default build)
BOARDS = [
    ("amoled18",  "Waveshare ESP32-S3-Touch-AMOLED-1.8",  None),
    ("round175c", "Waveshare ESP32-S3-Touch-AMOLED-1.75C", "sdkconfig.round"),
    ("watch206",  "Waveshare ESP32-S3-Touch-AMOLED-2.06",  "sdkconfig.watch"),
    ("square216", "Waveshare ESP32-S3-Touch-AMOLED-2.16",  "sdkconfig.square"),
]
IDS = [b[0] for b in BOARDS]
MAGIC = b"PTBOARD\0"
MARKER_OFFSET = 0x120          # the image header (24) + the first segment's header (8) + esp_app_desc_t (256)


# THE BENCH-ONLY COMMANDS (0.4.4): a build made for a bench (PT_POWER_BENCH=1: the console's p4sleep / tab5off) is never
# a release. Every packer of a release image calls this on the app: it stops the run if one of those commands is in it.
BENCH_ONLY = (b"p4sleep", b"tab5off")
def refuse_bench_image(path):
    data = open(path, "rb").read()
    found = [w.decode() for w in BENCH_ONLY if w in data]
    if found:
        sys.exit(f"{path}: a bench build (it has {', '.join(found)}: PT_POWER_BENCH=1) - not a release image; "
                 "rebuild without PT_POWER_BENCH")
    return path

def board_of_image(path):
    """the board id an app image is for; exits when it carries no marker"""
    with open(path, "rb") as f:
        f.seek(MARKER_OFFSET)
        mk = f.read(32)
    if mk[:8] != MAGIC:
        sys.exit(f"{path}: no board marker at 0x{MARKER_OFFSET:x} - built before 0.3.0's per-board images?")
    board = mk[8:].split(b"\0")[0].decode()
    if board not in IDS:
        sys.exit(f"{path}: board marker '{board}' is none of {IDS}")
    return board


def build_of_image(path):
    """the build id an app image carries (esp_app_desc_t.version, 32 bytes at 0x30: the
    firmware's PROJECT_VER, what the tank itself reports as its build)"""
    with open(path, "rb") as f:
        f.seek(0x20)
        desc = f.read(48)
    if desc[:4] != b"\x32\x54\xcd\xab":
        sys.exit(f"{path}: no app descriptor at 0x20")
    return desc[16:48].split(b"\0")[0].decode()


def name_of(board):
    return next(b[1] for b in BOARDS if b[0] == board)


# 0.4.4 (the I2C fix; the integration review of rel-0.4.4): a release image must carry the PATCHED I2C driver and must
# not carry the bench's fault command. The patched driver's marker string (firmware/i2c-s3/esp_driver_i2c/i2c_master.c
# pt_i2c_patched_marker, logged at boot by i2c_guard.c) is required; the fault command's log lines ("i2cfault:") refuse.
I2C_PATCHED_MARK = b"PT-I2C-PATCHED-5.4.1"
I2C_FAULT_MARK = b"i2cfault:"
def check_release_image(path):
    """exits unless the app image is fit to ship: the patched I2C driver in, the bench's fault command out"""
    with open(path, "rb") as f:
        data = f.read()
    if I2C_FAULT_MARK in data:
        sys.exit(f"{path}: a BENCH build (the i2cfault command is in it: -DPT_I2C_FAULT=1) - never a release image")
    if I2C_PATCHED_MARK not in data:
        sys.exit(f"{path}: no patched I2C driver in it (built with -DPT_I2C_STOCK=1, or not on ESP-IDF 5.4.1) - never a release image")
