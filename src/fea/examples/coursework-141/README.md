# 课程演示 · 双跨框架开孔

解压整个软件包，打开 `bin/fea.exe`。本目录随软件安装在 `examples/coursework-141/`。将要操作的模型复制到可写的练习目录，再用 **Ctrl+O** 打开副本。求解会在作业目录写入模型、结果和作业记录。随包的 **course-report.pdf** 是可直接投影的 21 页课程报告。

## 先走一遍无孔框架计算

1. 打开 `models/00-baseline-frame.rbm`。点 **Fit**，用画布底栏 **Mesh** 显示单元边。这个模型使用 617 个六节点平面应力三角形（TRI2）。要现场演示画图，另建 XY 草图，依次使用 **Polyline → Coordinates… → Enter** 闭合轮廓，使用 **Subtract → Circle** 开孔，再点 **Mesh → Generate 2D mesh…**。
2. 在 **Physics** 查看混凝土、柱脚约束、梁顶四段机柜力与框架面重力。选材料面时应见弹性模量 30 GPa、泊松比 0.2，厚度为 0.001 m。点 **Study → Check and solve → Start solver**，作业完成后到 **Results → Contours** 查看位移或应力。无孔基准在 Linux 复算的总竖向支反力为 **1203 N**，等于机柜荷载 840 N 与自重 363 N 之和。
3. 用 `models/01-frame-141.rbm` 展示已经赋值的试样 A。点 **Physics → Boundary conditions → Points → Clamped feet (y = 0)**，再点右栏已勾选的 **Displacement** 文字。三个柱脚共用一个点组，X、Y、Z 均启用且为 0 m。要看重力，点 **Physics → Environment → Surfaces → Double-span frame, TRI2 continuum → Gravitational acceleration**。作用于框架面的向量是 **(0, −9.81, 0) m/s²**。点组上的默认加速度对这些零体积、无附加重量的支点贡献零自重。
4. 让同学自行设置时打开 `models/02-assign-conditions.rbm`。该练习起点的柱脚尚未固支，框架面重力为零。点上述点组，勾 **Show available conditions → Displacement**，启用三个分量并填 0；再点框架面，把环境重力 Y 改为 −9.81。按 Enter 提交，点别处并选回，核对右栏读数。

![完成版中柱脚位移与框架面重力的右栏读数](supports-gravity.png)

## 孔位比较

| 模型 | 课堂用途 |
|---|---|
| `models/04-native-sketch-seed-A.rbm` | 原生草图划分的双孔试样 A，共 3188 个 TRI2。用于查看布尔开孔与曲边附近的离散。 |
| `models/06-fine-baseline.rbm` | 无孔正式细网格输入。梁顶最大下挠参考值为 0.950541 mm。 |
| `models/07-fine-opened.rbm` | 九组入围细网格中的终选输入。两孔心为 (2759.54, 3700.30) 和 (2959.21, 3718.45) mm。梁顶最大下挠参考值为 0.945935 mm，梁底 M 点下挠为 0.930521 mm。 |

06、07 文件包含网格、材料与条件，需要提交求解才有云图。两者分别有 171457、195861 个节点。现场时间较短时，用 00 演示实时计算，打开课程报告中的正式细网格对比图讲解优化结果。正式排序采用原生 TRI2 组装及 CHOLMOD 方程求解；桌面求解器的默认迭代方法为 CG。

## 四个创新功能从哪里打开

| 入口 | 演示数据与可观察结果 |
|---|---|
| **Mesh → Adaptive refinement** | 打开 `adaptive/l-base.rbm` 看 L 形件，再对照 `adaptive/l-adaptive-2.rbm`。同一基准的两轮局部细化使三角形数从 630 增至 925，相对残差指标从 0.918 降至 0.662。要现场发起孔板加密，打开 `models/05-adaptive-plate-solved.rbm`，点 **Start adaptive**；03 是同一课堂孔板的求解前输入。 |
| **Physics → Piezo control**，**Results → Control comparison** | `piezo/` 有无控、LQR、MPC 三个独立悬臂模型及其导出曲线。到对比页，依次点 **Import Baseline CSV…**、**Import LQR CSV…**、**Import MPC CSV…**，对应选择 `cantilever-none.csv`、`cantilever-LQR.csv`、`cantilever-MPC.csv`。选末端通道 `node:5:displacement:Z`。1660 个配对结果（0.0002–0.332 s）的 RMS 依次为 0.684757、0.478869、0.446974 mm。 |
| **Study → Residual diagnostics**，**Results → Reliability** | 先在本机运行 00，再看该作业的残差历史、结束状态和可用验算量。有可恢复诊断的作业可打开修复预览、核对目标模型并重算。 |
| **Assistant → Check and solve locally…** | 在打开的模型上从助手操作菜单发起本机预检并启动求解。使用自然语言驱动时，在提供商设置中填入自己的 DeepSeek 或兼容 API 的端点、模型和密钥。已验证的本地流程使用受控提供商响应，联网调用需用演示机的账号实测。 |
