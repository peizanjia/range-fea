# 智算机房液冷管线穿梁开孔布置

16:9 中文 Madrid Beamer。正文 18 页，附 3 页备查。入口为 `main.tex`，第 8–13 页在 `optimization.tex`，第 14–17 页在 `innovation.tex`。正文各页配有可编辑的中文讲稿，见相应的 `\note{…}`。

## 编译

将源文件和 `figures/` 放在同一目录，使用带中文语言包、Fandol 字体、Beamer 和 PGF/TikZ 的 TeX Live。已有全部排版图片，可离线编译。

```bash
xelatex -no-shell-escape -interaction=nonstopmode -halt-on-error main.tex
xelatex -no-shell-escape -interaction=nonstopmode -halt-on-error main.tex
```

## 读图与数值口径

- `first-*` 是课堂软件中的实景裁图。二维草图由 21 个精确坐标顶点绘成，坐标轴单位为 m。Gmsh 截图来自初始试样 A。课堂原生网格与正式选孔网格各自标注了算例、尺寸和用途。
- `opt-seed-*` 是新版 Range FEA 的孔位及网格截图。`opt-stress.pdf` 来自无孔正式计算场，`opt-gap-mesh.pdf` 来自终选网格连接关系，`opt-curves.pdf` 使用正式解的梁顶取样。梁顶评价量是最大向下位移，梁底 M 点另行报告。
- `inn-*` 为网格、压电、助手和诊断界面裁图。本次局部加密页使用 08 双孔试样的真实审阅窗口，三轮数据来自基准和两次细化后的原生求解。压电悬臂是独立实验。压电界面配对样点的 RMS 与含初态的参考 RMS 分列，助手本机求解验收使用受控提供商响应。

## 原始记录

在 Range FEA 仓库中，课程演示截图与本轮计算位于 `artifacts/coursework-planar-canvas-20261208/`。正式孔位、场文件及同网格复算位于 `artifacts/coursework-holes-141-range-fea-20261207/`。独立程序、说明书和原课程提交包位于 `artifacts/coursework-holes-141-20261207/submission/`。旧算例的原始基准见 `artifacts/adaptive-mesh-20261118/verified-benchmarks.json` 和 `artifacts/piezo-control-repair-20261112/native/verification.json`。
