# Range FEA 课程演示版操作手册

使用 `codex/coursework-demo`，或本机已合入演示快照的 `main`。本手册按英文界面的按钮名称说明。课堂路线使用 Linux 桌面构建，先现场复算静力梁和短压电算例，再播放已经验证的长轨迹。 [功能清单](COURSEWORK_DEMO_FEATURES.md) · [桌面验收记录](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md)

## 准备构建和演示文件

已有课程构建时，从该构建目录启动 `fea/fea`。同机已经准备好的构建为主工作区下的 `build/coursework-gui/fea/fea`，原生求解器为 `build/coursework-gui/fea-solver/fea-solver`。本机 `main` 测试工作树的源码入口为 `build/coursework-main-test/source`。两类路径均相对于主工作区。

从新的源码检出构建时，先初始化子模块。当前源码需要 Qt 6.10 或更高版本。压电数值后端使用 Python 3.10 或更高版本和 NumPy、SciPy。Linux 压电后端所用解释器必须是普通可执行文件，路径各级目录也须可直接访问。可以用 `python3 -m venv --copies` 在仓库 `artifacts/` 内准备环境，然后在该环境安装 NumPy、SciPy。配置时保留该环境的解释器路径。

```sh
# 在课程演示版源码根目录执行。先准备数值环境和 Qt 开发依赖。
num_python="$PWD/artifacts/coursework-runtime/python/bin/python3"
"$num_python" -B -c 'import numpy, scipy'
git submodule update --init --recursive
cmake -S src -B build/coursework-linux -G 'Unix Makefiles' \
  -DCMAKE_BUILD_TYPE=Release -DPython3_EXECUTABLE="$num_python"
cmake --build build/coursework-linux --parallel 2
./build/coursework-linux/fea/fea
```

`artifacts/` 下的原始数据和结果包属于本机验收附件。新克隆可以使用随仓库存放的梁模型，并按[重新生成算例](#重新生成算例)准备压电和 DWR 数据。复制已有结果包时，保持 JSON 和同目录的源文件一起移动。

| 本机素材 | 在主工作区的路径 | 课堂用法 |
| --- | --- | --- |
| 静力梁输入 | `artifacts/coursework-main-demo/models/beam-source.rbm` | 另存副本，现场求解、显示云图、探查节点或生成报告。 |
| 短压电 MPC 输入 | `artifacts/coursework-main-demo/models/nonlinear-MPC-20-step.rbm` | 另存副本，复算 20 步至 0.20 s。 |
| 1 mm／100 mm 幅值对照 | `artifacts/coursework-main-demo/nonlinear-small/coursework.json`、`artifacts/coursework-main-demo/nonlinear-sensor/coursework.json` | 每项三种控制工况的六秒轨迹和控制拍，适合离线讲解。 |
| 静力目标加密 | `artifacts/coursework-main-demo/dwr-study/coursework.json` | 查看 Uniform refinement、Left goal、Right goal 的误差、成本及标记。 |
| 索事件预测 | `artifacts/coursework-main-demo/cable-forecast/cable-forecasts.json` | 检查原生杆索状态、同电压预测、样本表和导出。 |
| 模态备用记录与视频 | `artifacts/coursework-next-20261130/rehearsal-b/modes/beam-00001.rbm`、同一彩排目录中的 `modal-mode4.mp4` | 保留同目录的 `beam-00001.rbm` 至 `beam-00004.rbm`。可浏览第 4 阶或直接播放已导出视频。 |
| 悬臂梁控制对比 CSV | `artifacts/manual-gui-workflow-audit-20261107/demo-final/fixtures/cantilever-{none,LQR,MPC}.csv` | 三份原生接受记录，用于 **Control comparison**。 |

## 工作区与作业流程

| 工作区 | 主要操作 |
| --- | --- |
| **Model** | 打开、回到文档树，查看材料、几何和显示。树收起时点 **Documents** 或从 **Panels** 恢复。 |
| **Mesh** | 从表面生成体网格，或查看受管候选网格。 |
| **Physics** | 选实体后编辑边界、初始、环境条件或打开压电配置。 |
| **Study** | 配置分析任务、检查求解器参数、查看 Jobs。 |
| **Results** | 切换 Contours、Animation、Curves、Control comparison，以及 **More** 中的结果工具。 |

首次开模型时，可先画几何再添加分析。已配置模型则先核对单选的文档和实际选区。建议把本次输入副本、结果和导出都留在一个课堂目录中。求解器 CLI 会把输入工作文件更新为结果链接，准备复算时保留一份原始输入。

1. 从 **File → Open model** 或 **Model → Open…** 打开模型。使用 **File → Save model as** 将课程输入保存为本次运行副本。
2. 选择一个模型文档，点 **Check and solve**。出现阻塞诊断时按对象修正，再次检查。只有在核对警告后才确认提交。未保存的模型会在必要时提示选择保存位置。
3. 在 **Study → Jobs** 查看本次作业及进度。需要终止时，选中该作业再用 **Cancel selected native job**，并等待终态。检查这次作业的结果状态、输出文件与求解日志，再用 **Open selected result as a separate document** 打开可用结果。
4. 在 **Results** 核对物理时间／模态记录和单位。若结果来自外部旧记录，页面可能只确认文件可读，作业关联仍需按显示的来源状态判断。续算时以可核验检查点为起点。 [作业与结果](NATIVE_MODEL_OPERATIONS.md#5-原生求解冻结输入进度取消和结果) · [恢复手册](RECOVERY_OPERATIONS.md)

## 现场复算静力梁

使用 `beam-source.rbm` 的副本。附件缺失时可用仓库内的 [Beam.rbm](../../src/fea/data/Beam.rbm) 复算静力。两个梁文件的材料、载荷和网格可能不同，报告各自加载的输入和结果。

1. 展开模型树，检查 **Model → Materials** 的实体材料分配。在 **Physics → Boundary conditions** 选 Load 查看载荷，选 Left、Right 检查已启用的位移约束分量。使用 **Viewport annotations** 检查载荷和支承出现在所选区域。Weight 的输入单位是 kg，箭头标注的力值取决于模型配置的重力。
2. 在 **Study → Analysis setup** 核对 **Stress analysis**，点击 **Check and solve**。在作业列表或通过自动打开的成功结果选中本次计算工件。
3. 进入 **Results → Contours**，选 **Displacement** 并开启 **Scalar** 展示位移云图。按需要启用变形显示或切换应力。记录变量、分量或模长、显示单位和变形比例。放大的形状用于查看变形。
4. 需要横剖面时，在 **Results → More** 选择创建剖切的入口，设置平面位置，选对应结果量。通过 **Report → Solver log file** 查看日志，通过 **Report → Create report** 选择 PDF 并核验报告中的网格、任务和结果。

### 从表面文件开始

打开 [Beam.tmsh](../../src/fea/data/Beam.tmsh)。从 **Study → Analysis setup** 或 Problem 页的 **Set up analysis…** 添加 **Stress analysis**。在 **Mesh → Generate tetrahedra** 对闭合表面生成体网格，检查体积实体和表面组；随后分配材料，在 Load 设置 Weight，在 Left／Right 设置位移支承，并在 **Physics → Environment** 确认重力分量。可沿用仓库的样例参数做一次从表面到结果的练习。 [应力与变形教程](../../src/fea/help/tutorials/en/tutorial_Stress_and_deformation_analysis.md)

### 核验同一作业的位移探针

1. 打开 **Results → More → Native job results**，选刚完成的作业。输入**物理节点 ID**，留空采用首个可用节点。选择对应的已保存记录后点 **Probe displacement**。
2. 核对记录号、时间、全局 XYZ 分量与模长。点击 **Export CSV**，核验 CSV 与探针使用同一记录和单位。原生位移单位通常为 m，曲线面板可能用 mm 展示。
3. 终帧可用时，点 **Show terminal result field** 定位同一节点的位移场。选择瞬态较早帧时，使用探针、CSV 或已有动画记录查看该帧。终帧按钮只定位已验证的终帧。

## 查看和导出动画

1. 打开已有模态记录的梁，或在专门的梁副本上于 **Analysis setup** 配置 **Modal analysis** 后求解。不同模态模型有各自的网格和质量设置。
2. 在 **Results → Animation** 保持单一文档。拖动记录条至目标记录，等待成功载入并核对频率或物理时间。有缺帧时浏览界面列出的有效记录。
3. 模态例选第 4 阶，点 **Play phase** 或拖动相位滑块。用 **Export cycle…** 选择约一周期输出；如要快速复核，设置 30 帧与 24 fps，导出后核对文件时长和不同画面。彩排中的这一配置约为 1.25 s。
4. 对瞬态使用普通 **Play / Pause** 与记录速率控制。速率以 fps 显示，物理时间使用记录中保存的值。选中的视图从结果区 **Export** 进行截图等导出。

## 现场复算短压电桁架

1. 用本次运行副本打开 `nonlinear-MPC-20-step.rbm`。从 **Physics → Piezo control** 查看已保存实验，确认杆索模型、传感电荷、输入电压、观测量与控制设置。需要查看矩阵时，工作台对当前已保存、已绑定的配方提供 FE／ROM 导出。
2. 点 **Check and solve**。这份模型使用原生非线性 FE、一个保留模态、10 ms FE 步长、50 ms 控制周期。验收日志应达到 **20 of 20** 和 **0.20 s**。数值依赖由电脑上的压电后端解释器提供。
3. 在原生作业里用节点 **103** 的 Y 位移读取终态。原生短算例彩排为约 **0.069196 m**。或者打开压电工作台的 **Accepted results**，对该作业导出接受采样。曲线上的请求电压和实际施加电压分别核对。
4. 对完整减振效果使用六秒结果包，或分别完整复算无控、LQR 和 MPC。按相同位移通道及采样网格比较 RMS。20 步输入用于现场确认求解与读出链路。

## 播放课程结果并导出样本

从 **Results → More → Coursework studies** 打开 **Open study package…**。选取包后先核对来源校验状态。有时间轴的视图可拖动游标或按 **Play**，在 **Samples** 检查同一样本，使用 **Export samples…** 生成 CSV。

### 线性化、几何非线性与控制对照

1. 分别打开 1 mm 和 100 mm 的 `coursework.json`。先在 **Uncontrolled · same applied input** 中看固定切线和非线性轨迹。未控 Y 位移时间历程的归一化 RMS 差分别为 **0.154%** 和 **27.85%**。小扰动全程受拉，大扰动有松弛及再拉紧。
2. 再选 **LQR · same applied input** 或 **MPC · same applied input**。同一幅值、同一施加电压下，比较原生非线性、独立参考、固定切线 FE 和固定 ROM。选对应的 **closed-loop control ticks**，查看 FE 与 ROM 的请求和上一拍施加电压。在 **same applied input** 视图同时看限幅、限速和索状态。
3. 100 mm 的电荷反馈案例中，LQR 和 MPC 相对各自无控基准的位移 RMS 降幅分别约 **55.94%** 和 **57.56%**。1 mm 和 100 mm 的控制反馈及权重配方不同。描述减振时用同一幅值下的受控与未控数据。 [数值计算口径](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md#几何非线性与-rom-控制)

### 索事件预测

打开 `cable-forecasts.json`，切换 **100 mm · forecast with common voltage**，将游标移到 **0.47 s / FE 第 47 步**。此处原生索状态为松弛。试张力用于判断是否进入松弛，查看实际索力用 **Native cable force**。切回 1 mm，核对同窗内的轨迹与索状态。导出时检查表里位移、电压、索力和 FE 步对应同一行。

### 目标导向网格加密

打开 `dwr-study/coursework.json`，依次选择 **Left goal** 和 **Right goal**，在 **Marked mesh** 观察同一粗网格上不同目标标记的单元。在 **Plots** 选各加密轨迹，比较目标量误差、自由度和累计耗时。在该制造解的 0.04 m 误差阈值下，目标加密首次达标时用 204 个自由度，均匀加密用 1,922 个。报告耗时时单列富集和伴随成本。 [原生对照和成本定义](../../scripts/benchmark/goal-oriented-mesh/NATIVE_CHECK.md)

### 独立的压电控制对比页

从 **Results → Control comparison** 依次用 **Import Baseline CSV… / Import LQR CSV… / Import MPC CSV…** 导入三份相符的 `cantilever` 采样。选共同的 **节点 5，Z 位移**通道，检查样本覆盖、物理时钟、RMS 和相对基准值。三份文件应是同一模型族和步长、同一实际采样网格的原生接受结果导出。最后用该页的 **Export CSV** 保存对齐后的对比。课程结果包使用上面的 **Coursework studies** 打开。

## 重新生成算例

这些命令从源码根目录执行。`libraries` 应指向该源码的已构建 Linux **Unix Makefiles** 树，包含求解器和匹配的静态库。数值脚本可使用上一节配置的 `num_python`。每次使用新的输出目录，保留输入、运行日志、`verification.json` 和包所引的 CSV／JSON。

### 生成短压电模型和两份长轨迹

```sh
libraries=build/coursework-linux
study=artifacts/coursework-manual-run-01
"$num_python" -B scripts/benchmark/nonlinear-piezo/run.py \
  --libraries "$libraries" --build build/coursework-preview \
  --output "$study/preview" --python "$num_python" \
  --classroom-preview MPC --sensor-only
```

打开新目录的 `mpc-initial.rbm` 按前述步骤复算。需要长轨迹时分别将输出改为 `$study/nonlinear-small` 和 `$study/nonlinear-sensor`。小幅组使用 `--small-disturbance`，大幅电荷反馈组使用 `--sensor-only`，两组均省去 `--classroom-preview MPC` 并为本次试验提供新的输出。每组完成后用 `coursework_study.py` 生成可播放包：

```sh
"$num_python" -B scripts/benchmark/coursework_study.py nonlinear \
  "$study/nonlinear-small" "$study/nonlinear-small/coursework.json"
"$num_python" -B scripts/benchmark/coursework_study.py nonlinear \
  "$study/nonlinear-sensor" "$study/nonlinear-sensor/coursework.json"
```

### 生成目标加密结果包

```sh
OPENBLAS_NUM_THREADS=1 "$num_python" -I -B \
  scripts/benchmark/goal-oriented-mesh/native_study.py \
  --libraries "$libraries" --build build/coursework-dwr --output "$study/dwr-study"
"$num_python" -I -B scripts/benchmark/goal-oriented-mesh/marker_view.py \
  "$study/dwr-study/verification.json"
"$num_python" -B scripts/benchmark/coursework_study.py mesh \
  "$study/dwr-study" "$study/dwr-study/coursework.json"
```

索事件预测包需要已有的冻结预测和原生轨迹证据。把完整证据放在同一源码根目录的 `artifacts/` 下，第二个参数选为该证据目录下尚未创建的子目录。现场可直接用交接中已核对哈希的结果包。 [索事件证据范围](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md#2026-12-01-索事件课程结果包)

```sh
evidence=artifacts/coursework-cable-events-20261201
"$num_python" -B scripts/benchmark/coursework_cable_preview.py \
  "$evidence" "$evidence/coursework-manual-replay"
```

## 项目、受管网格与 Assistant

- 在 **Project → Open or create project workspace…** 选择工作目录，通过 **Project models…** 浏览项目内的输入和结果。选中一个文档后用 **Freeze selected document snapshot** 保存带身份的不可变快照。 [项目目录与 CLI](PROJECT_CATALOG.md)
- 在具备对应 Worker 的 Windows 环境中，打开 **Mesh → Mesh candidates**，选择单个可用源，先 **Preview generation**，确认后 **Approve and generate this preview**。检查候选质量和源修订，再执行 **Preview selected candidate acceptance**、**Approve acceptance into a new document**。新文档上重新绑定物理条件。Linux 课程测试使用 **Generate tetrahedra**。 [候选网格工作流](NATIVE_MODEL_OPERATIONS.md)
- 在已经配置供应商及受信运行时的构建中，从 **Assistant** 查询当前模型及可用操作。先核查预览里的对象、修订和参数，再人工批准应用。原生求解提交后在 Jobs 查终态和结果。支持的独立核验、恢复和半步长提案见专门手册。 [Agent 操作](AGENT_OPERATIONS.md) · [恢复操作](RECOVERY_OPERATIONS.md)

## 排障和课堂检查清单

| 现象 | 处理 |
| --- | --- |
| 求解前提示缺少任务、材料或约束 | 检查单选文档，回到 **Analysis setup** 和相应实体，修正后重新 **Check and solve**。 |
| 重量或支承标注未出现 | 选中对应实体和边界条件，检查分量是否启用，并打开 **Viewport annotations**。 |
| 旧结果或导出按钮不可用 | 确认正在查看本次成功作业、有效记录以及当前结果量。打开原生结果后重新选择通道。 |
| 正常算完但没有可用的云图帧 | 确认求解配置写出场记录且已载入。瞬态较早帧的原生数值可从探针和 CSV 查阅。 |
| 课程包提示源文件缺失、摘要不一致 | 从原始包目录重新复制 JSON 和全部源文件，或重新从已验收数据生成包。 |
| 曲线时钟不同或通道缺失 | 重新从同一模型族和匹配网格的原生记录导出。比较页按原始时间步核对。 |
| MP4 或窗口显示不可用 | 先检查图形和多媒体运行环境，课堂可切换到已校核的视频、PNG 或结果包。 |
| 压电后端报 Python 或数值依赖问题 | 核对构建时选用的解释器、普通文件路径及 NumPy/SciPy，确认应用和 `fea-solver` 来自同一构建。 |

演示前至少做一次离线彩排。验收时记录分支和构建，保存静力作业终态、20 步压电终态、一个带单位的探针 CSV、第四阶模态视频，以及两张 DWR 的标记图。需要展示 Agent 或扩展时，按受信运行时能力和审批规则另外演练。 [Agent 运维手册](AGENT_OPERATIONS.md) · [课程验收记录](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md)
