"""Render the reviewed dependency snapshot as a deterministic PNG."""

import argparse
import json
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parent
COLORS = {
    "core": ("#EAF1FF", "#3E68B5", "CORE / 算法与基础"),
    "interface": ("#EDF3F9", "#53718C", "INTERFACE / 消费方接口"),
    "assets": ("#E9F7EE", "#33865A", "ASSETS / 资产与 metadata"),
    "runtime": ("#FFF0E8", "#C97543", "RUNTIME / 会话与 adaptor"),
    "builder": ("#FFF7D9", "#A68A28", "BUILDER / 离线构建"),
    "editor": ("#F1EBFF", "#8761B7", "EDITOR / 文档与视图"),
}
INK = "#24364D"
MUTED = "#667A91"
LINE = "#6A7C93"
LOAD = "#6B63A1"
WIDTH = 5050
MARGIN = 52
GAP = 44
PANEL_WIDTH = (WIDTH - MARGIN * 2 - GAP * 2) // 3
HEADER_HEIGHT = 315
CARD_GAP = 18
NODE_HEIGHT = 29
NODE_GAP = 5


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=ROOT / "dependencies.json")
    parser.add_argument("--output", type=Path, default=ROOT / "skyengine-dependencies.png")
    parser.add_argument("--font", default="C:/Windows/Fonts/msyh.ttc")
    parser.add_argument("--bold-font", default="C:/Windows/Fonts/msyhbd.ttc")
    parser.add_argument("--scale", type=float, default=1.5)
    return parser.parse_args()


class Renderer:
    def __init__(self, args):
        self.args = args
        self.fonts = {}
        self.measure = ImageDraw.Draw(Image.new("RGB", (1, 1)))
        self.draw = None
        self.issues = []
        self.edges = {"compile": 0, "load": 0}

    def font(self, size, bold=False):
        key = (size, bold)
        if key not in self.fonts:
            path = self.args.bold_font if bold else self.args.font
            self.fonts[key] = ImageFont.truetype(path, round(size * self.args.scale))
        return self.fonts[key]

    def width(self, text, size, bold=False):
        return self.measure.textlength(text, font=self.font(size, bold)) / self.args.scale

    def wrap(self, text, width, size, bold=False):
        lines = []
        for paragraph in text.split("\n"):
            current = ""
            for char in paragraph:
                if current and self.width(current + char, size, bold) > width:
                    lines.append(current)
                    current = char
                else:
                    current += char
            lines.append(current)
        return lines

    def p(self, values):
        return tuple(round(v * self.args.scale) for v in values)

    def rect(self, box, fill, outline=None, radius=8, width=1):
        self.draw.rounded_rectangle(self.p(box), radius=round(radius * self.args.scale),
                                    fill=fill, outline=outline, width=max(1, round(width * self.args.scale)))

    def text(self, xy, text, size=20, fill=INK, bold=False):
        self.draw.text(self.p(xy), text, font=self.font(size, bold), fill=fill)

    def centered(self, box, text, size=18, fill=INK, bold=False):
        x0, y0, x1, y1 = box
        while self.width(text, size, bold) > x1 - x0 - 16 and size > 12:
            size -= 1
        if self.width(text, size, bold) > x1 - x0 - 12:
            self.issues.append("Label exceeds node: " + text)
        self.text(((x0 + x1 - self.width(text, size, bold)) / 2, (y0 + y1 - size * 1.25) / 2 - 1),
                  text, size, fill, bold)

    def line(self, points, fill=LINE, width=1.8, dashed=False):
        for first, second in zip(points, points[1:]):
            x1, y1 = first
            x2, y2 = second
            length = math.hypot(x2 - x1, y2 - y1)
            if not dashed:
                self.draw.line(self.p((*first, *second)), fill=fill, width=max(1, round(width * self.args.scale)))
                continue
            if not length:
                continue
            for start in range(0, math.ceil(length), 12):
                stop = min(start + 7, length)
                a = (x1 + (x2 - x1) * start / length, y1 + (y2 - y1) * start / length)
                b = (x1 + (x2 - x1) * stop / length, y1 + (y2 - y1) * stop / length)
                self.draw.line(self.p((*a, *b)), fill=fill, width=max(1, round(width * self.args.scale)))

    def arrow(self, point, direction, color):
        x, y = point
        dx = 8 if direction == "left" else -8
        self.draw.polygon([self.p((x, y)), self.p((x + dx, y - 4.2)), self.p((x + dx, y + 4.2))], fill=color)

    def source_lines(self, row, width):
        result = []
        for name in row["sources"]:
            result.extend(self.wrap(name, width - 26, 18, True))
        return result

    def row_height(self, row):
        source_width = 480
        names = len(self.source_lines(row, source_width)) * 25
        note = len(self.wrap(row["note"], source_width - 28, 16)) * 22
        own = 24 if row.get("owner") else 0
        return max(97, max(len(row["links"]), len(row["loads"])) * (NODE_HEIGHT + NODE_GAP) + 20,
                   names + note + own + 35)

    def card_height(self, card):
        return 71 + sum(self.row_height(row) for row in card["rows"]) + 12

    def column_height(self, column):
        return 67 + sum(self.card_height(card) + CARD_GAP for card in column["cards"])

    def dependencies(self, targets, target_x, target_width, center_y, source_x, source_y, side):
        if not targets:
            return
        total = len(targets) * (NODE_HEIGHT + NODE_GAP) - NODE_GAP
        y0 = center_y - total / 2
        is_load = side == "right"
        color = LOAD if is_load else LINE
        spine = source_x + (22 if is_load else -22)
        target_edge = target_x if is_load else target_x + target_width
        ys = [y0 + i * (NODE_HEIGHT + NODE_GAP) + NODE_HEIGHT / 2 for i in range(len(targets))]
        self.line([(source_x, source_y), (spine, source_y)], color, dashed=is_load)
        self.line([(spine, min(ys + [source_y])), (spine, max(ys + [source_y]))], color, dashed=is_load)
        for index, (target, y) in enumerate(zip(targets, ys)):
            self.line([(spine, y), (target_edge, y)], color, dashed=is_load)
            self.arrow((target_edge, y), side, color)
            node = (target_x, y - NODE_HEIGHT / 2, target_x + target_width, y + NODE_HEIGHT / 2)
            self.rect(node, "#F5F3FC" if is_load else "#F4F7FB", "#D8D2EA" if is_load else "#D8E1ED", 6)
            self.centered(node, target, 18, "#524B7C" if is_load else "#3A506C")
            self.edges["load" if is_load else "compile"] += 1

    def row(self, x, y, width, row, index):
        height = self.row_height(row)
        if index % 2:
            self.rect((x + 6, y, x + width - 6, y + height), "#FAFCFE", radius=3)
        left = x + 18
        left_width = 494
        source_x = left + left_width + 45
        source_width = 480
        right = source_x + source_width + 45
        right_width = x + width - 18 - right
        mid_y = y + height / 2
        fill, accent, _ = COLORS[row["role"]]
        names = self.source_lines(row, source_width)
        notes = self.wrap(row["note"], source_width - 28, 16)
        box_height = len(names) * 25 + len(notes) * 22 + (24 if row.get("owner") else 0) + 24
        top = mid_y - box_height / 2
        self.dependencies(row["links"], left, left_width, mid_y, source_x, mid_y, "left")
        self.dependencies(row["loads"], right, right_width, mid_y, source_x + source_width, mid_y, "right")
        self.rect((source_x, top, source_x + source_width, top + box_height), fill, accent, 9, 1.6)
        text_y = top + 10
        for name in names:
            self.text((source_x + 13, text_y), name, 18, INK, True)
            text_y += 25
        if row.get("owner"):
            self.text((source_x + 13, text_y), "M  " + row["owner"], 15, accent, True)
            text_y += 24
        for note in notes:
            self.text((source_x + 13, text_y), note, 16, MUTED)
            text_y += 22
        return height

    def card(self, x, y, card):
        height = self.card_height(card)
        self.rect((x, y, x + PANEL_WIDTH, y + height), "white", "#D5DFEB", 12)
        self.rect((x, y, x + PANEL_WIDTH, y + 61), "#ECF2F8", radius=12)
        self.text((x + 19, y + 10), card["name"], 25, INK, True)
        label_width = self.width(card["name"], 25, True)
        self.text((x + label_width + 40, y + 17), card["path"], 17, MUTED)
        next_y = y + 71
        for index, row in enumerate(card["rows"]):
            next_y += self.row(x, next_y, PANEL_WIDTH, row, index)
        return height

    def column(self, x, column):
        y = HEADER_HEIGHT
        self.text((x + 3, y), column["title"], 24, INK, True)
        self.text((x + 165, y + 39), "编译 / 链接依赖（目标引用）", 17, MUTED, True)
        self.text((x + 710, y + 39), "实现目标 + 模块入口", 17, MUTED, True)
        self.text((x + 1163, y + 39), "装载依赖（目标引用）", 17, LOAD, True)
        y += 67
        for card in column["cards"]:
            y += self.card(x, y, card) + CARD_GAP

    def render(self, data):
        body_height = max(self.column_height(column) for column in data["columns"])
        footer_y = HEADER_HEIGHT + body_height + 8
        height = footer_y + 237
        image = Image.new("RGB", self.p((WIDTH, height)), "#F4F7FB")
        self.draw = ImageDraw.Draw(image)
        self.text((MARGIN, 28), "SkyEngine  模块与 Plugins 依赖图", 48, INK, True)
        self.text((MARGIN, 95), "资产 / runtime / builder / editor 边界 · 当前代码关系快照 · " + data["date"], 23, MUTED)

        lx = MARGIN + 2
        for key, (_, color, label) in COLORS.items():
            self.rect((lx, 145, lx + 15, 160), color, radius=3)
            self.text((lx + 25, 139), label, 19, INK, True)
            lx += self.width(label, 19, True) + 65
        self.line([(MARGIN + 4, 201), (MARGIN + 100, 201)], LINE, 2.4)
        self.arrow((MARGIN + 100, 201), "right", LINE)
        self.text((MARGIN + 115, 184), "实线：CMake 编译 / 链接依赖", 21, INK, True)
        self.line([(MARGIN + 590, 201), (MARGIN + 686, 201)], LOAD, 2.4, True)
        self.arrow((MARGIN + 686, 201), "right", LOAD)
        self.text((MARGIN + 701, 184), "虚线：manifest / fallback / 后端装载依赖", 21, LOAD, True)
        self.text((MARGIN + 1375, 184), "箭头始终指向被依赖方；M 标记持久 metadata owner。", 21, MUTED)
        self.text((MARGIN, 232), "每条泳道重复展示目标引用：同名节点即同一 target。左实线、右虚线分流，避免全局连线交叉。", 21, MUTED)
        self.text((MARGIN, 265), "同一源框内多个 target 合并展示：箭头是组内直接对外依赖的并集，组内链接省略；斜线分隔的引用框同理。", 20, MUTED)

        for index, column in enumerate(data["columns"]):
            self.column(MARGIN + index * (PANEL_WIDTH + GAP), column)

        self.rect((MARGIN, footer_y, WIDTH - MARGIN, footer_y + 202), "#E7EEF7", radius=12)
        self.text((MARGIN + 22, footer_y + 15), "边界与阅读约定", 24, INK, True)
        notes = [
            "Framework 与 Sandbox 基础编辑层不 include / link Content；Content 实现消费方接口，SandboxModule 属于应用装配层。",
            "Content 仅管理 World / Curve 等基础内容；Aurora / Animation / Audio / Particle / Weather 各自持有领域资产与 metadata。",
            "图展示仓库完整能力，不代表当前配置全部启用；未展开三方库、测试、生成工具、平台附加依赖与组内静态链接。",
            "只将 CMake LINK_LIBS 等链接关系画为实线；Launcher / SandboxEditor 的构建与部署顺序依赖不作为链接边。",
            "虚线以 modules_editor / modules_game / modules_asset_tool 合集为准；缺少虚线仅表示没有显式装载依赖，不表示无运行期服务交互。",
        ]
        for index, note in enumerate(notes):
            self.text((MARGIN + 22, footer_y + 53 + index * 28), note, 18, MUTED)
        if self.issues:
            for issue in self.issues:
                print(issue)
            return 1
        self.args.output.parent.mkdir(parents=True, exist_ok=True)
        image.save(self.args.output, optimize=True)
        print(json.dumps({"output": str(self.args.output), "size": image.size, "edges": self.edges,
                          "cards": sum(len(c["cards"]) for c in data["columns"]),
                          "rows": sum(len(card["rows"]) for c in data["columns"] for card in c["cards"])}, ensure_ascii=False))
        return 0


def main():
    args = parse_args()
    for path in (args.data, Path(args.font), Path(args.bold_font)):
        if not path.is_file():
            print("Missing input: " + str(path))
            return 1
    if args.scale <= 0:
        print("Scale must be positive.")
        return 1
    data = json.loads(args.data.read_text(encoding="utf-8"))
    return Renderer(args).render(data)


if __name__ == "__main__":
    raise SystemExit(main())
