# 智算机房液冷管线穿梁开孔布置

16:9 中文 Madrid Beamer，全稿含 20 页主讲和 3 页备查。[第一部分](optimization.tex)可单独编译为 8 页，也由[完整报告](main.tex)在封面后直接引入。全稿第 2–9 页讲解尾号 141 的孔位优化，第 10–14 页演示建模与求解，第 15–19 页演示[软件扩展](innovation.tex)。其中第 15 页是可单独编译的 [Agent 工具调用逻辑图](agent-loop.tex)。各页的中文讲稿保存在 `\note{…}` 中。

## 编译

将源文件和 `figures/` 放在同一目录，使用带中文语言包、Fandol、Beamer、PGF/TikZ 和 `subfiles` 的 TeX Live。第一部分的独立入口为 `optimization.tex`，全稿入口为 `main.tex`。在仓库根目录运行以下命令，输出位于 `build/coursework-beamer/`。

```bash
out="$PWD/build/coursework-beamer"
mkdir -p "$out"
cd docs/rounds/2026-12-08-coursework-interface/beamer
latexmk -xelatex -outdir="$out" optimization.tex
latexmk -xelatex -outdir="$out" agent-loop.tex
latexmk -xelatex -outdir="$out" main.tex
```

## 读图与数值口径

- `first-*` 是课堂软件中的实景裁图。二维草图由 21 个精确坐标顶点绘成，坐标轴单位为 m。Gmsh 截图来自初始试样 A。课堂原生网格与正式选孔网格各自标注了算例、尺寸和用途。
- 载荷箭头与方案 A 的 75 mm 试移由 TikZ 按坐标绘制。无孔应力图、终选孔位、狭缝网格与梁顶位移曲线均取自正式计算。梁顶峰值用于选孔，梁底跨中另报位移变化率。
- 选型估算为粗网格约 1.5 s、细网格约 7 s。方案 A 用 Gmsh 与独立 SciPy 程序单线程交替复测 50/10、25/5 mm 各三次，全流程中位数为 **1.34 s、8.34 s**。同一协议下 Range FEA 与 CHOLMOD 的中位数为 **2.51 s、10.98 s**。两档均重新建网、求解并提取峰值。20/4 mm 窄缝终选使用单独的网格设置。[独立程序计时](../../../../artifacts/coursework-beamer-part1-20261209/timing-scipy.json) · [Range FEA 计时](../../../../artifacts/coursework-beamer-part1-20261209/timing.json)
- `inn-*` 为网格、压电、助手和诊断界面裁图。本次局部加密页使用 08 双孔试样的真实审阅窗口，三轮数据来自基准和两次细化后的原生求解。压电悬臂是独立实验。压电界面配对样点的 RMS 与含初态的参考 RMS 分列。
- Agent 逻辑图依据 `AgentTaskRunner` 的模型请求、工具分派和结果回传绘制。图下的[柱脚修复记录](../../../../artifacts/study-monitor-20261208/agent-repair/verification.json)使用真实 DeepSeek 接口，测试程序分别批准了修改和复算。相邻助手界面页展示的杆、梁工具链测试采用预设提供商响应。

## 原始记录

在 Range FEA 仓库中，课程演示截图与本轮计算位于 `artifacts/coursework-planar-canvas-20261208/`。正式孔位、场文件及同网格复算位于 `artifacts/coursework-holes-141-range-fea-20261207/`。独立程序、说明书和原课程提交包位于 `artifacts/coursework-holes-141-20261207/submission/`。旧算例的原始基准见 `artifacts/adaptive-mesh-20261118/verified-benchmarks.json` 和 `artifacts/piezo-control-repair-20261112/native/verification.json`。
