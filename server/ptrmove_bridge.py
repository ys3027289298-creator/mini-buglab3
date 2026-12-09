"""ptrmove C 核心的 ctypes 桥接。

服务端读路径不自己做偏移乘法：位置计算与元素读取都调用
build/libptrmove.so 里的 pm_position / pm_read_elem
（同一份被验收测试和纳秒基准链接的 C 实现），保证“服务端用的偏移
计算”就是验收的那个公式。
"""

from __future__ import annotations

import ctypes
import os


class PtrMoveError(RuntimeError):
    pass


class PtrMoveLib:
    def __init__(self, lib_path: str):
        if not os.path.exists(lib_path):
            raise PtrMoveError(
                f"ptrmove shared library not found: {lib_path}; "
                "run `make libptrmove` first"
            )
        self.path = os.path.abspath(lib_path)
        self.lib = ctypes.CDLL(self.path)

        self.lib.pm_position.argtypes = [
            ctypes.c_uint64,   # start
            ctypes.c_size_t,  # width
            ctypes.c_size_t,  # steps
            ctypes.POINTER(ctypes.c_uint64),  # pos out
        ]
        self.lib.pm_position.restype = ctypes.c_int

        self.lib.pm_read_elem.argtypes = [
            ctypes.c_void_p,   # base
            ctypes.c_size_t,   # buf_len
            ctypes.c_uint64,   # start
            ctypes.c_size_t,   # width
            ctypes.c_size_t,   # steps
            ctypes.c_void_p,   # out
            ctypes.c_size_t,   # out_cap
        ]
        self.lib.pm_read_elem.restype = ctypes.c_int

    def position(self, start: int, width: int, steps: int) -> int:
        """返回 C 核心算出的字节位置 start + steps*width。"""
        pos = ctypes.c_uint64(0)
        rc = self.lib.pm_position(
            ctypes.c_uint64(start),
            ctypes.c_size_t(width),
            ctypes.c_size_t(steps),
            ctypes.byref(pos),
        )
        if rc != 0:
            raise PtrMoveError(
                f"pm_position rejected args start={start} width={width} "
                f"steps={steps} (overflow or bad width)"
            )
        return int(pos.value)

    def read_elem(self, buf: bytearray | bytes, start: int,
                  width: int, steps: int) -> bytes:
        """经 C pm_read_elem 完成定位 + 边界检查 + 拷贝，返回 width 字节。"""
        if width <= 0 or width > 64:
            raise PtrMoveError(f"unsupported width {width}")
        # from_buffer 直接引用 bytearray 的内存（零拷贝）；bytes 则复制一份。
        if isinstance(buf, bytearray):
            arr = (ctypes.c_ubyte * len(buf)).from_buffer(buf)
            keep = buf
        else:
            arr = (ctypes.c_ubyte * len(buf)).from_buffer_copy(bytes(buf))
            keep = arr
        out = (ctypes.c_ubyte * width)()
        rc = self.lib.pm_read_elem(
            ctypes.cast(arr, ctypes.c_void_p),
            ctypes.c_size_t(len(buf)),
            ctypes.c_uint64(start),
            ctypes.c_size_t(width),
            ctypes.c_size_t(steps),
            ctypes.cast(out, ctypes.c_void_p),
            ctypes.c_size_t(width),
        )
        if rc < 0:
            raise IndexError(
                f"pm_read_elem out of range / bad args: start={start} "
                f"width={width} steps={steps} buflen={len(buf)}"
            )
        _ = keep  # 保持缓冲引用直到调用结束
        return bytes(out[:width])
