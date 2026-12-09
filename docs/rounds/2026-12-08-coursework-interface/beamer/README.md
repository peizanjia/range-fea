# 计算力学实践课程报告

[完整课件](course-report.pdf)采用 16:9 中文 Madrid Beamer。全稿共 23 页，其中 21 页主讲、2 页备查。源文件 [main.tex](main.tex) 串联各节，逐页讲稿在相应的 `\note` 中。

| 全稿页码 | 内容 | 源文件 |
|---|---|---|
| 2–5 | 学号 141 的载荷、四维优化、粗筛与精化、终选结果 | [双孔优化](optimization.tex) |
| 6 | 无孔框架的应力显示与竖向平衡 | [完整报告](main.tex) |
| 7–9 | Agent 的工具循环、能力边界、柱脚修复 | [逻辑图](agent-loop.tex)与[实际界面](innovation.tex) |
| 10–11 | 自适应网格的残差标记与双孔试样实测 | [细化原理与结果](innovation.tex) |
| 12–14 | 振动控制目标、模态截断、全阶复核与现有软件路线 | [控制背景](control.tex) |
| 15–21 | 原生模型接入、作动和传感、控制器、激励、示波器与输出 | [控制台演示](control-workbench.tex) |
| 22–23 | 模型、原始记录与方法出处 | [备查](main.tex) |

## 编译

使用 TeX Live 的 XeLaTeX、Fandol、Beamer、PGF/TikZ 和 `subfiles`。源稿和 `figures/` 放在同一目录。从仓库根目录执行下列命令即可编译全稿及可独立使用的章节。

```bash
out="$PWD/build/coursework-beamer"
mkdir -p "$out"
cd docs/rounds/2026-12-08-coursework-interface/beamer
latexmk -xelatex -outdir="$out" main.tex optimization.tex control.tex agent-loop.tex
```

[四页作业 PDF](../../../../artifacts/coursework-beamer-20261210/report/double-hole-optimization.pdf)、[十页控制 PDF](../../../../artifacts/coursework-beamer-20261210/report/structure-control.pdf)和[可携带的 TeX 与配图包](../../../../artifacts/coursework-beamer-20261210/report/course-report-source.zip)位于本机本轮交付目录。单独使用压缩包时，在解压目录运行 `latexmk -xelatex main.tex` 即可编译。下表中的原始求解记录位于 Range FEA 项目内。

## 图像与计算记录

后续增加功能页时，用该功能在软件中的实际画面支撑说明。选图时保留当前模型、字段或作业状态，局部放大要能读出关键值。载荷示意图、工具流程图和独立计算曲线在图注中按原用途标识。涉及多个入口或不同求解记录时，在投影片上标出模型、窗口和比较时间窗。

| 内容 | 屏幕上的证据 | 原始依据 |
|---|---|---|
| 框架与孔位 | 封面及第 2、3、6 页为 Range 的模型、荷载、试样 A 网格和无孔结果窗口。第 4、5 页展示正式数据生成的狭缝网格和评价边曲线。 | [课堂实景](../../../../artifacts/coursework-planar-canvas-20261208/)、[正式孔位与场结果](../../../../artifacts/coursework-holes-141-range-fea-20261207/)。粗、细单次约 1.5 s 和 7 s 是选型估算。相同单线程协议下，独立程序三次测量的中位数为 1.34/8.34 s，Range FEA 与 CHOLMOD 为 2.51/10.98 s。[独立程序计时](../../../../artifacts/coursework-beamer-part1-20261209/timing-scipy.json) · [Range FEA 计时](../../../../artifacts/coursework-beamer-part1-20261209/timing.json) |
| 助手 | Range 的工具调用图、操作菜单、带文档编号的诊断草稿，以及从批准后的结果文件重开的柱脚模型。 | [柱脚修复记录](../../../../artifacts/study-monitor-20261208/agent-repair/verification.json)。该次调用了真实 DeepSeek 接口与原生求解器，测试程序给定三处固支意图并分别批准修改和复算。 |
| 网格细化 | 初始标记与同一研究结束时的网格。 | [12 月 9 日的实际界面及作业](../../../../artifacts/coursework-adaptive-clicks-20261209/)。50% 用于每轮标记，40% 是整体指标目标。表内位移取固定探针。 |
| 有限元模型与端口 | `context-antenna` 取自[原生模型窗](../../../../src/fea/examples/antenna-control/native-model.png)，`context-ports` 取自[天线工作台](../../../../src/fea/examples/antenna-control/n5-ringdown-scope.png)。`control-bind` 和 `control-geometry` 显示模型修订、作动杆、测量杆及节点编号。 | [从原生文档打开控制台](../../../../artifacts/control-workbench-20261209/native-entry/)、[天线模型与工程](../../../../src/fea/examples/antenna-control/README.md) |
| 控制器与外力 | 天线的推杆、反馈、半正弦和 CSV 设置页，以及 CSV 运行的实际输入曲线。主程序的 Piezo control 另有内置算法和已完成握手的外部控制器连接卡。 | [本轮界面、握手与短时求解记录](../../../../artifacts/coursework-beamer-20261210/control/verification.json)、[外力 CSV](../../../../src/fea/examples/antenna-control/hammer.csv)。`context-modal` 取自[悬臂 MPC 的配置摘要](../../../../artifacts/coursework-gui-redesign-20261130/desktop-piezo-final/piezo-shape.png)。 |
| 计算、在线显示和导出 | 天线切换到 N19 与 E832 的运行中画面、N5 全时程、CSV 与 JSON 导出按钮。 | [120 s 全阶计算、逐通道 CSV 与收据](../../../../artifacts/control-workbench-20261209/full-120-final/)。N5 结果取 90–120 s 的位移峰峰值。 |
| 压电悬臂 | Results 的 Control comparison 窗口显示末端位移和实际电压。 | [原生悬臂记录](../../../../artifacts/piezo-control-repair-20261112/native/verification.json)。按界面配对的 1660 点计算 0.0002–0.332 s 的 RMS。 |

COMSOL 与 MATLAB 的脚本接口、与 Simulink 的联合求解功能各有官方说明。VibrationVIEW 提供振动台试验控制。本报告对比工作流程与输入要求，未计量跨产品操作耗时。[LiveLink for MATLAB](https://www.comsol.com/livelink-for-matlab) · [LiveLink for Simulink](https://www.comsol.com/livelink-for-simulink) · [VibrationVIEW](https://vibrationresearch.com/software/vibrationview/)
