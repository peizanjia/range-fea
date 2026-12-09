# 课程演示 · 双跨框架开孔

解压整个软件包，打开 `bin/fea.exe`。本目录随软件安装在 `examples/coursework-141/`。将要操作的模型复制到可写的练习目录，再用 **Ctrl+O** 打开副本。求解会在作业目录写入模型、结果和作业记录。随包的 **course-report.pdf** 是可直接投影的 21 页课程报告。

## 先走一遍无孔框架计算

1. 打开 `models/00-baseline-frame.rbm`。点 **Fit**，用画布底栏 **Mesh** 显示单元边。这个模型使用 617 个六节点平面应力三角形（TRI2）。要现场演示画图，另建 XY 草图，依次使用 **Polyline → Coordinates… → Enter** 闭合轮廓，使用 **Subtract → Circle** 开孔，再点 **Mesh → Generate 2D mesh…**。
2. 在 **Physics** 查看混凝土、柱脚约束、梁顶四段机柜力与框架面重力。选材料面时应见弹性模量 30 GPa、泊松比 0.2，厚度为 0.001 m。点 **Study → Check and solve → Start solver**。弹出的 **Job monitor** 显示本次作业的状态、耗时和求解日志。关闭窗口后，可在 **Study → Jobs** 选中同一作业，再点 **Job monitor**。状态为 **Failed** 时点 **Repair with Assistant**。助手读取本次错误和模型条件，在你确认修改后重新提交，返回新作业的编号和状态。状态为 **Succeeded** 时到 **Results → Contours** 查看位移或应力。无孔基准在 Linux 复算的总竖向支反力为 **1203 N**，等于机柜荷载 840 N 与自重 363 N 之和。
3. 用 `models/01-frame-141.rbm` 展示已经赋值的试样 A。点 **Physics → Boundary conditions → Points → Clamped feet (y = 0)**，再点右栏已勾选的 **Displacement** 文字。三个柱脚共用一个点组，X、Y、Z 均启用且为 0 m。要看重力，点 **Physics → Environment → Surfaces → Double-span frame, TRI2 continuum → Gravitational acceleration**。作用于框架面的向量是 **(0, −9.81, 0) m/s²**。点组上的默认加速度对这些零体积、无附加重量的支点贡献零自重。
4. 让同学自行设置时打开 `models/02-assign-conditions.rbm`。该练习起点的柱脚尚未固支，框架面重力为零。点上述点组，勾 **Show available conditions → Displacement**，启用三个分量并填 0；再点框架面，把环境重力 Y 改为 −9.81。按 Enter 提交，点别处并选回，核对右栏读数。

![完成版中柱脚位移与框架面重力的右栏读数](supports-gravity.png)

## 孔位比较

| 模型 | 课堂用途 |
|---|---|
| `models/04-native-sketch-seed-A.rbm` | 原生草图划分的双孔试样 A，共 3188 个 TRI2。用于查看布尔开孔与曲边附近的离散。 |
| `models/08-gmsh-adaptive-seed-A.rbm` | Gmsh 生成的课堂试样 A。初始有 604 个六节点平面应力单元、1409 个节点，两条孔边各自保存圆心和 0.1 m 半径。用于现场运行局部加密。 |
| `models/06-fine-baseline.rbm` | 无孔正式细网格输入。梁顶最大下挠参考值为 0.950541 mm。 |
| `models/07-fine-opened.rbm` | 九组入围细网格中的终选输入。两孔心为 (2759.54, 3700.30) 和 (2959.21, 3718.45) mm。梁顶最大下挠参考值为 0.945935 mm，梁底 M 点下挠为 0.930521 mm。 |
| `models/09-fine-opened-solved.rbm` | 用 07 完成正式细网格计算时保存的结果，含 195861 个节点的位移和 96482 个 TRI2 的应力。上台时用 **Ctrl+O** 打开它，在 **Results → Contours** 选择位移或应力云图。表中的下挠取竖向分量 −Uy。 |

06、07 文件包含复算用的网格、材料与条件，分别有 171457、195861 个节点。现场可用 00 演示提交求解，再用 09 展示终选孔位的云图。正式排序采用原生 TRI2 组装和 CHOLMOD 方程求解，桌面求解器默认使用 CG。

09 预存了 143274 对相邻面单元，减少首次打开细网格的等待。文件中邻接表之前的 27207492 字节与正式求解存档逐字节相同，覆盖网格、材料、条件和全部结果字段。

打开 09 时可能看到 **Number of intersected elements found = 226**。标记集中在两孔之间 0.5 mm 的窄带。对提示涉及的 1000 对单元逐对复核，719 对共顶点，278 对共边，另 3 对之间的净距均大于 0.10 mm，落入相交检查的数值容差。逐对面积检查没有检出重叠，全部 96482 个二次三角形的映射雅可比行列式均为正。课堂展示可直接使用保存的结果。

## 查看云图和静态变形

在 **Results → Contours** 切换结果量。视窗中的色带标出当前量的单位和范围。勾选 **Displacement** 后，输入 **Deformation scale**，再按 Enter 或点 **Apply**。也可点 **Fit deformation to model** 让位移在视窗里清楚可见。

单个静力结果在 **Results → Animation** 中可用 **Play deformation** 播放，或拖动相位条。动画在原形和放大后的变形之间循环，幅值由已应用的变形缩放比例和动画面板里的 **Amplitude** 共同决定。瞬态结果仍按已保存的时间记录播放。

## 在双孔框架上运行局部自适应加密

1. 打开 08 的练习副本，点画布底栏 **Mesh** 显示单元边。若要从草图重建，在 XY 画布画闭合框架轮廓，选 **Subtract → Circle** 画两个完整圆。在提交草图前点 **Mesh → Generate 2D mesh…**，将 **Element** 设为 **Six-node triangle (TRI2)**，**Mesher** 设为 **Gmsh**。08 的目标边长为 0.35 m，孔边另有尺寸控制。
2. 点 **Mesh → Adaptive refinement**。设置 **Adaptive target**，点 **Start adaptive**。只有输入时，软件会先求解基准网格。网格预览用蓝色斜线标出本轮指标贡献大的单元。邻接单元可能随之细分，以便共享边的两侧使用同一组节点。
3. 看每轮的单元数、指标、固定位置的位移和停止原因。百分比表示能量归一化的平衡残差，不能据此给出梁顶下挠的误差百分比。用结果按钮打开本轮模型，在 **Physics → Boundary conditions** 选择 **Foot 1** 等柱脚线组，再点 **Displacement**。四个机柜区间各承担 210 N，三柱脚的竖向反力合计应等于 840 N 加当前网格积分得到的自重。
4. 演示四边形时，新建 XY 草图，在 **Generate 2D mesh…** 里选 **Four-node quadrilateral (QUAD1)** 和 **Native**。生成的材料域全用四边形。完成材料、约束和载荷设置后，从同一入口启动自适应。三节点三角形也沿用该流程。

每轮从当前位移恢复应力，计算单元内部的力平衡残差、相邻单元沿共享边传递的力之差以及自由或受载边与给定边力的差。软件把单元按贡献从大到小排序，选取累计达到平方指标总和 50% 的最少一组。三角形按共享边分裂，四边形将必要的分边沿对边传到邻居。材料、厚度、重力、约束及机柜力沿原实体组传给子单元。08 的孔边新增节点还会投到保存的圆上。旧模型缺少显式圆定义时，只能沿其中已有的离散边界继续细分。

## 四个创新功能从哪里打开

| 入口 | 演示数据与可观察结果 |
|---|---|
| **Mesh → Adaptive refinement** | 打开 `adaptive/l-base.rbm` 看 L 形件，再对照 `adaptive/l-adaptive-2.rbm`。同一基准的两轮局部细化使三角形数从 630 增至 925，相对残差指标从 0.918 降至 0.662。要现场发起孔板加密，打开 `models/05-adaptive-plate-solved.rbm`，点 **Start adaptive**；03 是同一课堂孔板的求解前输入。 |
| **Physics → Piezo control**，**Results → Control comparison** | `piezo/` 有无控、LQR、MPC 三个独立悬臂模型及其导出曲线。到对比页，依次点 **Import Baseline CSV…**、**Import LQR CSV…**、**Import MPC CSV…**，对应选择 `cantilever-none.csv`、`cantilever-LQR.csv`、`cantilever-MPC.csv`。选末端通道 `node:5:displacement:Z`。1660 个配对结果（0.0002–0.332 s）的 RMS 依次为 0.684757、0.478869、0.446974 mm。 |
| **Study → Residual diagnostics**，**Results → Reliability** | 先在本机运行 00，再看该作业的残差历史、结束状态和可用验算量。有可恢复诊断的作业可打开修复预览、核对目标模型并重算。 |
| **Assistant → Check and solve locally…** | 在打开的模型上从助手操作菜单发起本机预检并启动求解。使用自然语言驱动时，在提供商设置中填入自己的 DeepSeek 或兼容 API 的端点、模型和密钥。已验证的本地流程使用受控提供商响应，联网调用需用演示机的账号实测。 |
