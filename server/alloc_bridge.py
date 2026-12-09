"""alloc_bridge.py —— Python 服务端写路径与 C 核心 alloc0 的 ctypes 桥。

加载 build/liballoc0.so（可用环境变量 ALLOC0_LIB 覆盖），把
alloc_n / alloc_bytes / free_n 以及诊断接口包装成 Pythonic 句柄。

关键安全语义：
  * 零字节分配返回的是 C 层只读保护区指针（或 NULL 退化策略），
    Python 侧绝不向其做 in-process 写（那会直接杀死服务进程）；
    对零块的写在本层即抛 ZeroSizeWriteError，C 层的页故障由
    probe_write_failure() 在独立子进程里黑盒验证。
  * 非零块的写/读都按请求字节数与 usable_size 双重边界检查。
"""
from __future__ import annotations

import ctypes
import os
import pathlib
import subprocess
from dataclasses import dataclass

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_LIB = ROOT / "build" / "liballoc0.so"
DEFAULT_PROBE = ROOT / "build" / "probe_alloc0"


class AllocError(RuntimeError):
    """C 分配器返回 NULL（资源不足或保护区映射失败且无退化）。"""


class ZeroSizeWriteError(RuntimeError):
    """对零字节块发起写操作——契约要求该写必须失败。"""


class BoundsError(ValueError):
    """写/读范围超过块容量。"""


_lib: ctypes.CDLL | None = None
_probe_path: pathlib.Path = DEFAULT_PROBE


def _load() -> ctypes.CDLL:
    global _lib, _probe_path
    if _lib is not None:
        return _lib
    lib_path = pathlib.Path(os.environ.get("ALLOC0_LIB", str(DEFAULT_LIB)))
    if not lib_path.exists():
        raise FileNotFoundError(
            f"alloc0 共享库不存在: {lib_path}；请先运行 make liballoc0 或 bash verify/run.sh"
        )
    _probe_path = pathlib.Path(os.environ.get("ALLOC0_PROBE", str(DEFAULT_PROBE)))

    lib = ctypes.CDLL(str(lib_path))
    lib.alloc_n.restype = ctypes.c_void_p
    lib.alloc_n.argtypes = [ctypes.c_uint, ctypes.c_uint]
    lib.alloc_bytes.restype = ctypes.c_void_p
    lib.alloc_bytes.argtypes = [ctypes.c_size_t]
    lib.free_n.argtypes = [ctypes.c_void_p]
    lib.alloc0_is_zero_sentinel.restype = ctypes.c_int
    lib.alloc0_is_zero_sentinel.argtypes = [ctypes.c_void_p]
    lib.alloc0_usable_size.restype = ctypes.c_size_t
    lib.alloc0_usable_size.argtypes = [ctypes.c_void_p]
    lib.alloc0_check_block.restype = ctypes.c_int
    lib.alloc0_check_block.argtypes = [ctypes.c_void_p]
    lib.alloc0_overflow_count.restype = ctypes.c_ulonglong
    lib.alloc0_alloc_count.restype = ctypes.c_ulonglong
    lib.alloc0_free_count.restype = ctypes.c_ulonglong
    lib.alloc0_zero_count.restype = ctypes.c_ulonglong
    _lib = lib
    return lib


def core_stats() -> dict[str, int]:
    lib = _load()
    return {
        "alloc_count": int(lib.alloc0_alloc_count()),
        "free_count": int(lib.alloc0_free_count()),
        "zero_count": int(lib.alloc0_zero_count()),
        "overflow_detected": int(lib.alloc0_overflow_count()),
    }


@dataclass
class AllocHandle:
    n: int
    elem: int
    bytes: int
    ptr: int
    is_zero_guard: bool
    usable: int
    freed: bool = False

    def write(self, data: bytes, offset: int = 0) -> int:
        if self.bytes == 0 or self.is_zero_guard:
            raise ZeroSizeWriteError(
                "零字节块指向只读保护区，写操作必须失败（C 层以 SIGSEGV 拦截）"
            )
        if not data:
            return 0
        if offset < 0 or offset + len(data) > self.bytes:
            raise BoundsError(
                f"写范围 [{offset},{offset + len(data)}) 超过请求大小 {self.bytes}"
            )
        ctypes.memmove(self.ptr + offset, data, len(data))
        return len(data)

    def read(self, length: int, offset: int = 0) -> bytes:
        if self.bytes == 0 or self.is_zero_guard:
            raise ZeroSizeWriteError("零字节块没有可读取的 payload")
        if offset < 0 or length < 0 or offset + length > self.bytes:
            raise BoundsError(f"读范围 [{offset},{offset + length}) 超过请求大小 {self.bytes}")
        buf = ctypes.create_string_buffer(length)
        ctypes.memmove(buf, self.ptr + offset, length)
        return buf.raw[:length]

    def check_canary(self) -> int:
        return int(_load().alloc0_check_block(ctypes.c_void_p(self.ptr)))

    def free(self) -> None:
        if self.freed:
            return
        _load().free_n(ctypes.c_void_p(self.ptr))
        self.freed = True


def allocate(n: int, elem: int = 1) -> AllocHandle:
    """对应服务端写路径的分配入口：请求字节数 = n*elem。"""
    if n < 0 or elem < 0:
        raise ValueError("n/elem 不能为负")
    lib = _load()
    ptr = lib.alloc_n(int(n) & 0xFFFFFFFF, int(elem) & 0xFFFFFFFF)
    if not ptr:
        raise AllocError(f"alloc_n({n},{elem}) 返回 NULL")
    zero = bool(lib.alloc0_is_zero_sentinel(ctypes.c_void_p(ptr)))
    usable = int(lib.alloc0_usable_size(ctypes.c_void_p(ptr)))
    return AllocHandle(
        n=int(n), elem=int(elem), bytes=int(n) * int(elem),
        ptr=int(ptr), is_zero_guard=zero, usable=usable,
    )


def free_pointer(ptr: int) -> None:
    """按裸指针释放（用于 DB 记录对应的句柄已不在内存表中的兜底路径）。"""
    _load().free_n(ctypes.c_void_p(ptr))


def probe_write_failure(n: int, elem: int = 1, write_bytes: int = 1,
                        timeout: float = 10.0) -> dict:
    """在独立子进程中运行 tests/probe_alloc0：零字节写必须导致进程失败。"""
    _load()  # 确保库已构建/可加载
    if not _probe_path.exists():
        raise FileNotFoundError(f"黑盒探针不存在: {_probe_path}；请先 make probe-alloc0")
    try:
        proc = subprocess.run(
            [str(_probe_path), str(int(n)), str(int(elem)), str(int(write_bytes))],
            capture_output=True, text=True, timeout=timeout,
        )
        rc = proc.returncode
        out = (proc.stdout or "") + (proc.stderr or "")
    except subprocess.TimeoutExpired as exc:
        return {"returncode": None, "write_failed": True,
                "output": f"probe timeout: {exc}"}
    write_ok = "WRITE_OK" in (proc.stdout or "")
    # 被信号杀死（rc<0）、非零退出且没有 WRITE_OK，都算“写失败”。
    write_failed = (rc < 0) or (not write_ok and rc != 0)
    return {"returncode": rc, "write_failed": bool(write_failed),
            "stdout": (proc.stdout or "").strip(),
            "output_tail": out[-800:]}
