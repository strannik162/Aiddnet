#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Инструмент для карт DDNet/Teeworlds (.map, формат CDataFile).

Умеет:
  inspect <map>   - показать размеры, тайлы (фриз/смерть/твёрдое), точки спавна

Формат:
  header  : "DATA" + 8 * int32 (version, size, swaplen, numItemTypes,
            numItems, numRawData, itemSize, dataSize)
  типы    : numItemTypes * (int32 type, int32 start, int32 num)
  оффсеты : numItems * int32
  данные  : numRawData * int32 offset, numRawData * int32 uncompressedSize
  items   : (int32 typeAndId, int32 size, data...) подряд
  data    : zlib-сжатые блоки подряд
"""

import struct
import sys
import zlib

# --- константы из game/mapitems.h -------------------------------------------
MAPITEMTYPE_VERSION = 0
MAPITEMTYPE_INFO = 1
MAPITEMTYPE_IMAGE = 2
MAPITEMTYPE_ENVELOPE = 3
MAPITEMTYPE_GROUP = 4
MAPITEMTYPE_LAYER = 5

LAYERTYPE_TILES = 2

TILESLAYERFLAG_GAME = 1
TILESLAYERFLAG_TELE = 2
TILESLAYERFLAG_SPEEDUP = 4
TILESLAYERFLAG_FRONT = 8
TILESLAYERFLAG_SWITCH = 16
TILESLAYERFLAG_TUNE = 32

TILE_EMPTY = 0
TILE_SOLID = 1
TILE_DEATH = 2
TILE_NOHOOK = 3
TILE_FREEZE = 9
TILE_UNFREEZE = 11
TILE_DFREEZE = 12
TILE_LFREEZE = 144
TILE_LUNFREEZE = 145

ENTITY_OFFSET = 255 - 16 * 4  # 191
ENTITY_SPAWN = 1
ENTITY_SPAWN_RED = 2
ENTITY_SPAWN_BLUE = 3

TILE_NAMES = {
    0: "empty",
    1: "solid",
    2: "death",
    3: "nohook",
    9: "freeze",
    11: "unfreeze",
    12: "dfreeze",
    144: "lfreeze",
    145: "lunfreeze",
}


class MapFile:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.raw = f.read()
        self.path = path
        self._parse()

    def _parse(self):
        raw = self.raw
        if raw[:4] != b"DATA":
            raise ValueError("не DATA-файл: %r" % raw[:4])
        (self.version, self.size, self.swaplen, self.num_item_types,
         self.num_items, self.num_raw_data, self.item_size,
         self.data_size) = struct.unpack_from("<8i", raw, 4)

        off = 36
        self.item_types = []
        for _ in range(self.num_item_types):
            t, start, num = struct.unpack_from("<3i", raw, off)
            self.item_types.append((t, start, num))
            off += 12

        self.item_offsets = list(struct.unpack_from("<%di" % self.num_items, raw, off))
        off += 4 * self.num_items
        self.data_offsets = list(struct.unpack_from("<%di" % self.num_raw_data, raw, off))
        off += 4 * self.num_raw_data
        self.data_sizes = list(struct.unpack_from("<%di" % self.num_raw_data, raw, off))
        off += 4 * self.num_raw_data

        self.items_start = off
        self.data_start = len(raw) - self.data_size

        # items в порядке типов: восстановим (type, id, data)
        self.items = {}  # type -> list[(id, bytes)]
        idx = 0
        for (t, start, num) in self.item_types:
            for k in range(num):
                rel = self.item_offsets[idx]
                idx += 1
                type_and_id, size = struct.unpack_from("<2i", raw, self.items_start + rel)
                item_type = (type_and_id >> 16) & 0xFFFF
                item_id = type_and_id & 0xFFFF
                data = raw[self.items_start + rel + 8: self.items_start + rel + 8 + size]
                self.items.setdefault(item_type, []).append((item_id, data))

    def data_block(self, index):
        if index < 0:
            return b""
        start = self.data_offsets[index]
        size = self.data_sizes[index]
        end = self.data_offsets[index + 1] if index + 1 < self.num_raw_data else self.data_size
        return zlib.decompress(self.raw[self.data_start + start: self.data_start + end])

    def groups(self):
        return [d for (_id, d) in self.items.get(MAPITEMTYPE_GROUP, [])]

    def layers(self):
        return [d for (_id, d) in self.items.get(MAPITEMTYPE_LAYER, [])]


def parse_group(data):
    # CMapItemGroup_v1: version, offsetX, offsetY, parallaxX, parallaxY, startLayer, numLayers
    return struct.unpack_from("<7i", data, 0)


def parse_tiles_layer(data):
    """CMapItemLayerTilemap (v3, 92 байта) либо v2 (60/80).

    Раскладка (CColor здесь — 4 float, 16 байт):
      0  int m_Version (слоя)      4  int m_Type       8  int m_Flags
      12 int m_Version (item)      16 int m_Width      20 int m_Height
      24 int m_Flags               28 CColor m_Color   44 int m_ColorEnv
      48 int m_ColorEnvOffset      52 int m_Image      56 int m_Data
      60 int m_aName[3] (v3)       72 int m_Tele ... 88 int m_Tune
    """
    layer_version, layer_type, layer_flags = struct.unpack_from("<3i", data, 0)
    item_version = struct.unpack_from("<i", data, 12)[0]
    w, h, flags = struct.unpack_from("<3i", data, 16)
    image, data_index = struct.unpack_from("<2i", data, 52)
    res = {
        "layer_type": layer_type,
        "layer_flags": layer_flags,
        "item_version": item_version,
        "width": w,
        "height": h,
        "flags": flags,
        "image": image,
        "data": data_index,
    }
    if len(data) >= 92:
        res["tele"], res["speedup"], res["front"], res["switch"], res["tune"] = struct.unpack_from("<5i", data, 72)
    else:
        res["tele"] = res["speedup"] = res["front"] = res["switch"] = res["tune"] = -1
    return res


def tiles_from_data(blob, w, h):
    """CTile: index, flags, skip, mustbe0."""
    n = w * h
    out = []
    for i in range(n):
        idx, fl, sk, _must = struct.unpack_from("<4B", blob, i * 4)
        out.append((idx, fl, sk))
    return out


def inspect(path):
    m = MapFile(path)
    print("карта: %s" % path)
    print("версия файла: %d, items: %d, data: %d" % (m.version, m.num_items, m.num_raw_data))

    groups = m.groups()
    print("групп: %d" % len(groups))

    game_layer = None
    all_layers = []
    for gi, g in enumerate(groups):
        (gver, ox, oy, px, py, start, num) = parse_group(g)
        if gi == 0:
            print("  группа 0: offset=(%d,%d) parallax=(%d,%d) слоёв=%d" % (ox, oy, px, py, num))
        for li in range(num):
            lidx = start + li
            if lidx >= len(m.layers()):
                continue
            ld = m.layers()[lidx]
            layer_version, layer_type, layer_flags = struct.unpack_from("<3i", ld, 0)
            if layer_type != LAYERTYPE_TILES:
                # квадрады/звуковые слои пропускаем
                continue
            info = parse_tiles_layer(ld)
            info["group"] = gi
            info["layer_index"] = lidx
            all_layers.append(info)
            if info["flags"] & TILESLAYERFLAG_GAME:
                game_layer = info

    if game_layer is None:
        print("ИГРОВОЙ СЛОЙ НЕ НАЙДЕН — карта не загрузится сервером!")
        return None

    w, h = game_layer["width"], game_layer["height"]
    print("игровой слой: %dx%d тайлов (%dx%d px)" % (w, h, w * 32, h * 32))

    blob = m.data_block(game_layer["data"])
    tiles = tiles_from_data(blob, w, h)

    counts = {}
    spawns = []
    freeze_cells = []
    for y in range(h):
        for x in range(w):
            idx, fl, sk = tiles[y * w + x]
            counts[idx] = counts.get(idx, 0) + 1
            if idx >= ENTITY_OFFSET:
                ent = idx - ENTITY_OFFSET
                if ent in (ENTITY_SPAWN, ENTITY_SPAWN_RED, ENTITY_SPAWN_BLUE):
                    spawns.append((x, y, ent))
            elif idx in (TILE_FREEZE, TILE_DFREEZE, TILE_LFREEZE):
                freeze_cells.append((x, y))

    print("тайлы по типам (только непустые):")
    for k in sorted(counts):
        if k == TILE_EMPTY:
            continue
        name = TILE_NAMES.get(k, "entity" if k >= ENTITY_OFFSET else "tile_%d" % k)
        print("   %-9s (%3d): %d" % (name, k, counts[k]))

    print("точек спавна в игровом слое: %d" % len(spawns))
    for (x, y, e) in spawns[:10]:
        print("   spawn type=%d tile=(%d,%d) pos=(%d,%d)" % (e, x, y, x * 32 + 16, y * 32 + 16))

    for info in all_layers:
        if info["flags"] & TILESLAYERFLAG_GAME:
            continue
        other = tiles_from_data(m.data_block(info["data"]), info["width"], info["height"])
        nspawn = sum(1 for (idx, _f, _s) in other if idx >= ENTITY_OFFSET and (idx - ENTITY_OFFSET) in (1, 2, 3))
        if nspawn:
            print("   + слой %d (flags=%d): %d спавнов" % (info["layer_index"], info["flags"], nspawn))

    if freeze_cells:
        xs = [c[0] for c in freeze_cells]
        ys = [c[1] for c in freeze_cells]
        print("фриз-тайлы: %d шт., bbox x=[%d..%d] y=[%d..%d] (px x=[%d..%d] y=[%d..%d])" % (
            len(freeze_cells), min(xs), max(xs), min(ys), max(ys),
            min(xs) * 32, (max(xs) + 1) * 32, min(ys) * 32, (max(ys) + 1) * 32))
    else:
        print("ВНИМАНИЕ: в игровом слое нет фриз-тайлов (freeze/dfreeze/lfreeze)!")

    return {
        "width": w, "height": h,
        "spawns": spawns, "freeze": len(freeze_cells),
    }


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    cmd = argv[1]
    if cmd == "inspect":
        inspect(argv[2])
        return 0
    print("неизвестная команда: %s" % cmd)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
