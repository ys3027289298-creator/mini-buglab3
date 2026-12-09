"""确定性元素数据集 —— 指针偏移服务的内容 oracle。

C 核心（src/ptrmove.c）只负责“位置 = 起点 + 步数 × 元素宽度”的地址计算
与边界检查；数据集里每个元素的内容由本模块按固定布局生成，服务端与
server/e2e_check.py 共用同一规则，因此“读出来的值属于那一步的元素”
可以被逐字节核对。

元素 i、宽度 w 的布局（与 tests/test_ptrmove.c 的 pat_byte 一致）：
  * 第 b 个字节（0 <= b < min(w, 8)）是下标 i 的小端编码，w<8 时自然截断；
  * 第 8..w-1 个字节是固定尾标 (0xA0 + b) & 0xFF。

于是宽度 4 的第 3 个元素为 03 00 00 00（解码整数 3），
宽度 1 的第 3 个元素为 03 —— 正是工单开头的两个标志性读数。
"""

from __future__ import annotations

from dataclasses import dataclass

MAX_WIDTH = 32
MAX_ELEMS = 1_000_001


def elem_bytes(index: int, width: int) -> bytes:
    """返回第 index 个元素的 width 个规范字节。"""
    if not (1 <= width <= MAX_WIDTH):
        raise ValueError(f"elem_width must be in 1..{MAX_WIDTH}, got {width}")
    if index < 0:
        raise ValueError("element index must be non-negative")
    head_len = min(width, 8)
    mask = (1 << (8 * head_len)) - 1
    head = (index & mask).to_bytes(head_len, "little")
    if width <= 8:
        return head
    tail = bytes((0xA0 + b) & 0xFF for b in range(8, width))
    return head + tail


@dataclass
class Dataset:
    name: str
    elem_width: int
    n_elems: int
    buf: bytearray

    @property
    def byte_len(self) -> int:
        return len(self.buf)

    def slice_at(self, start: int, steps: int) -> bytes:
        """按契约公式定位并取出该步元素的字节（纯 Python oracle，
        仅供 e2e 比对；服务端真实读路径走 C 库 pm_read_elem）。"""
        off = start + steps * self.elem_width
        end = off + self.elem_width
        if off < 0 or end > len(self.buf):
            raise IndexError(
                f"read out of range: start={start} steps={steps} "
                f"width={self.elem_width} off={off} end={end} len={len(self.buf)}"
            )
        return bytes(self.buf[off:end])


def make_dataset(name: str, elem_width: int, n_elems: int) -> Dataset:
    if not (1 <= elem_width <= MAX_WIDTH):
        raise ValueError(f"elem_width must be in 1..{MAX_WIDTH}")
    if not (1 <= n_elems <= MAX_ELEMS):
        raise ValueError(f"n_elems must be in 1..{MAX_ELEMS}")
    buf = bytearray(n_elems * elem_width)
    for i in range(n_elems):
        eb = elem_bytes(i, elem_width)
        off = i * elem_width
        buf[off:off + elem_width] = eb
    return Dataset(name=name, elem_width=elem_width, n_elems=n_elems, buf=buf)


def decode_value(value_hex: str, width: int) -> int | None:
    """宽度 <= 8 时按小端无符号整数解码（即元素下标在该宽度下的值）；
    更宽的元素含固定尾标，不做整数解码。"""
    if width > 8:
        return None
    return int.from_bytes(bytes.fromhex(value_hex), "little", signed=False)
