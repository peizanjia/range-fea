# Range FEA 使用手册

功能与操作参考，2026-12-10。对应 `codex/coursework-gui` 的源码基线 `1d2c769`，以五阶段主窗口为主。菜单保留英文，说明采用中文。操作路径来自源码和随包案例，重点教程配有 12 月 10 日的实际求解和界面记录。安装包、可选后端及各平台的实际能力以对应构建为准。

[课程提交版图文手册](../rounds/2026-12-10-user-manual/COURSE_ATTACHMENT.md) 使用四个可跟做的任务，附真实界面、作业结果和核对方法。

## 0. 安装、工作区与单位

Windows 便携版完整解压后打开 **bin/fea.exe**。当前安装器声明的系统最低版本为 Windows 10 build 17763。独立控制示例可用 **Open-Control.cmd** 或示例的 **Open-Antenna-Control.cmd**。Linux 的课程构建入口是 `build/coursework-gui/fea/fea`，配套求解器通常在同一安装的可执行目录。编译选项、可选组件和 Windows 验收见[构建与打包](../rounds/2026-12-08-coursework-interface/WINDOWS.md)。

顶栏 **Model → Mesh → Physics → Study → Results**。左侧树选模型及 **Points / Lines / Surfaces / Volumes**，中央画布核对位置，右侧面板编辑当前对象。窗口较窄时点 **Tree** 恢复模型树。**Panels** 控制面板和传统工具栏，**Reset workspace layout** 恢复布局。传统 **File / Geometry / Problem / Solution / Report / Help** 菜单适合查找完整命令。观察编辑面板的实体范围，多文件打开时确认当前文档。

显示和录入按字段上的单位。平面坐标与长度常用 m，弹性模量 Pa，密度 kg/m³，力 N，时间 s。课堂数据 200 mm 应录入 0.200 m。用单位、方向及实际物理 ID 校对载荷与测点。

## 1. 第一次运行静力分析

1. 将随包 [00-baseline-frame.rbm](../../src/fea/examples/coursework-141/models/00-baseline-frame.rbm) 复制到可写练习目录。在 **Model → Open…** 打开副本，点 **Fit** 看全图。用底栏 **Mesh** 显示 617 个 TRI2 面单元。
2. **Model → Geometry** 检查面厚度 0.001 m。**Physics → Materials** 核对混凝土弹性模量 30 GPa、泊松比 0.2。分别打开 **Boundary conditions** 和 **Environment** 核对三处柱脚、四段梁顶机柜力和框架面自重。
3. **Study → Check and solve → Start solver**。按预检提示处理错误，若出现警告，先读原因再确认。**Job monitor** 显示作业号、状态、进度、耗时和日志，关闭后可到 **Study → Jobs** 找回同一作业。
4. 作业显示 **Succeeded** 后打开结果，进入 **Results → Contours** 看位移或 von Mises 应力。核对变量、单位和色带。用 **Results → Reliability** 读当前作业提供的核验量。无孔基准的竖向支反力为 1203 N，等于四段机柜合力 840 N 与自重 363 N 之和。[随包操作单与数值证据](../../src/fea/examples/coursework-141/README.md)

![无孔框架原生作业的位移模长结果，带单位、色标与实际模型](../rounds/2026-12-10-user-manual/figures/F08.png)

想练习补条件时另开 [02-assign-conditions.rbm](../../src/fea/examples/coursework-141/models/02-assign-conditions.rbm)。在柱脚点组补全 X、Y、Z 方向零位移，在框架面将重力 Y 设置为 −9.81 m/s²。按 Enter 提交后重新选中该实体，核对读数。02 与无孔基准 00 是两个算例，分别核对各自的作业与结果。

## 2. Model · 文件、几何与选择

| 功能 | 入口与用法 |
|---|---|
| 模型、会话、结果文件 | **File → New / Open / Save / Save as / Rename / Close model**，常用快捷键 Ctrl+N/O/S/Shift+S/W。原生模型常用二进制 `.rbm` 或文本 `.ram`。**File → Session** 新建、打开、保存或关闭 `.ras` 会话。**Reload results / Drop results** 按提示重载或清除指定模型的结果。比较方案时分别存副本，原生计算可能产生 MODEL/LINK 及关联结果文件。 |
| 项目与冻结快照 | **File → Project → Open or create project workspace… / Project models… / Freeze selected document snapshot**。切换项目先保存并关闭当前文档。冻结时只选一个文档。重开时核对工作源文件、已保存副本或冻结快照及其修订。[项目目录和快照](PROJECT_CATALOG.md) |
| 几何交换 | **File → Open model** 选择 Range 模型、旧 `.tmsh/.bmsh`、RAW 或 STL。**File → Export** 选择 MSH、RAW、STL ASCII/二进制。`Export MSH model` 对应旧 Range 网格扩展名。导入后检查尺度、面法向、边界组和可赋物理属性。 |
| 从空白建二维模型 | **Model → New… → 2D sketch (XY plane)**。用 **Polyline / Rectangle / Circle** 绘制，**Coordinates…** 精确输入，多段线按 Enter 闭合。选择 **Union / Intersect / Subtract** 进行区域布尔。需要保留孔时，在同一草图上先完成开孔，再执行 **Mesh → Generate 2D mesh…**。 **Apply** 会以默认参数提交。 **Snap** 控制吸附，**Undo contour** 撤回当前轮廓。 |
| 选择和创建物理实体组 | 在树点击组名，或画布 **Select → Points / Lines / Surfaces** 点选。Ctrl 增减选区。裸节点或单元边预高亮后通过 **Create point region / Create edge region** 成组，再赋材料或边界。可在 **Model → Documents / Geometry / Materials / Display** 查看文档、几何属性、材料和显示。 |
| 三维建模和变换 | **Model → New… → 3D model**。**Geometry → Draw** 能添加点、线、三角形、四边形、圆、椭圆、四面体、六面体、圆柱、球和 RAW 几何。用 **Scale, translate, rotate** 变换，使用 **Boolean operations** 做并、差、交。**Undo / Redo** 回到模型操作历史。 |
| 实体编辑、修补和派生几何 | **Geometry → Line / Surface** 从面边生成线，分组、补孔、翻转或统一法向，粗化、查找或拆分相交单元。节点及单元工具可查坏单元、合并近点、移动或删除节点、创建/删除单元，也可合并或删除实体。**Special tools** 有重复节点和单元清理、点在面内检测、表面四面体化及几何整合。**Cut / Iso / Stream line / Scalar field / Vector field** 可创建和编辑派生对象，需选择相应几何、场量或结果。 |

## 3. Mesh · 生成、核对与比较

| 功能 | 入口与用法 |
|---|---|
| 原生二维网格 | **Mesh → Generate 2D mesh…**，输入 **Target edge length (m)**。**Native** 可选三节点 TRI1、六节点 TRI2、四节点 QUAD1。生成后打开边线，查看孔内是否留空、边界是否分组、最小区域是否有足够分辨率。 |
| 带圆孔的 Gmsh 二维网格 | 同一窗口选择 **Gmsh** 与 TRI1 或 TRI2，需构建提供的 helper 或环境可用的 Gmsh。完整圆孔的相关原生模型可保存圆心与半径供后续细化。已有的 08 示例可直接用于加密。 |
| 三维体网格 | 选闭合面模型，**Mesh → Generate tetrahedra**。按需启用 **Check surface integrity**，设置 **Quality mesh / Maximum element volume**，点 **Generate mesh**。已有体网格或结果时按窗口选择是否复用已有节点或使用结果尺寸场。生成会更新当前网格，完成后复核体单元和边界。 |
| 显示、检查与敏感性 | 用 **Mesh → Display**、底栏 **Mesh**、节点和编号及 **Report → Model statistics** 检查网格，必要时使用 Geometry 修补工具。**Mesh → Adaptive refinement** 计算合格平面模型的局部加密，详见第 8 节。**Mesh → Mesh candidates** 查看工作流中提供的候选，逐个核对候选来源与目标模型。 |

从零练习可画 0.30 m × 0.12 m 矩形，在 (0.10, 0.06) 和 (0.20, 0.06) m 各减去半径 0.015 m 的圆，生成目标边长 0.01 m 的 TRI2，核对两个孔均为空。该练习做到生成网格。完整的静力验算使用第 1 节随包无孔框架。[草图步骤与完整框架坐标](../rounds/2026-12-08-coursework-interface/README.md)

## 4. Physics · 材料、边界和分析输入

| 功能 | 入口与用法 |
|---|---|
| 材料与几何属性 | **Physics → Materials** 先选实体，再勾选库条目赋值，随即核对当前实体所用材料。可新增、编辑、删除库材料或解除赋值。温度相关属性按属性表编辑。**Model → Geometry** 按实体类型设点体积、线截面积或面厚度。截面和面内假设须按模型工况复核。 |
| 固支、载荷与相关边界 | **Physics → Boundary conditions**。切换选取类型，点目标实体，开启所需条件和分量，读 **Applied to** 和 **Viewport annotations**。位移单位 m。课程线组的 **Force** 为每条线单元合力 N。总力应按实际离散分配，不等长边应按贡献换算，加载后核对整组总力和方向。 |
| 初始状态和环境 | **Physics → Initial / Environment**，选实体后添加或编辑相应条件，如初位移、速度、温度和重力。平面框架面 Y 向重力为 −9.81 m/s²。检查输入作用于面、线还是点。 |
| 压电与天线 | **Physics → Piezo control → Edit experiment…** 配置原生压电实验；**Physics → Control workbench…** 接入受支持的固定臂根天线。各自的数据、后端和比较方法见第 9 节。 |

## 5. Study · 分析、求解与作业

| 功能 | 入口与用法 |
|---|---|
| 分析类型及任务顺序 | **Study → Analysis setup → Set up analysis…** 或 **Problem → Problem(s) task flow**，用 **Add problem type** 添加，核对顺序与迭代，再 **Apply tasks**。已配置模型按类型显示时间、模态、声学、辐射视因子和网格重构设置。 |
| 静力、模态和结构动力学 | 静力先核对约束、材料及载荷。模态在 **Modal analysis setup** 配置方法、模态数、迭代和容差，求解后在结果中选频率与振型。普通应力任务的 GUI **Time stepping** 属于旧一阶松弛。受支持的二阶应力瞬态通过 `range-model-command` 的 `analysis.structural_dynamics.configure` 或模型接口配置，再由 `fea-solver` 求解。设置时间步、输出间隔、阻尼、初值和激励，选 Newmark、广义 α 或满足稳定步长的中心差分。[结构动力学设置](../development/playbooks/structural_dynamics.md) |
| 其他物理任务 | 当前任务选择器还包括声学、静电、静磁、不可压黏流、污染物扩散、传热、流体传热、辐射换热及网格重构。静磁依赖静电，流体传热及污染物扩散需流场，辐射换热需传热。先查内置 **Help → Help** 的 General、Tutorials、Theory，再在具体分析中核对材料、BC/IC/EC、任务顺序及已发布验证。公开任务选择器排除了多孔介质流和通用波动。 |
| 线性方程配置 | **Study → Solver settings** 或 **Problem → Setup Problem(s) matrix solver** 调整当前物理任务所用方法的求解参数。窗口分别列 CG 和 GMRES 的迭代、容差及日志频率等参数。迭代残差是方程求解的证据，网格误差还需要空间离散核对。 |
| 监测点 | **Problem → Define monitoring points**，选择变量，输入 XYZ 或引用已选节点/单元。**Report → Monitoring points** 或 **Results → More** 看已记录的监测量。 |
| 预检、提交与取消 | **Study → Check and solve → Start solver**。未保存时先按 **Choose location…** 存入可写练习目录。**Job monitor** 看状态、日志及原因；可取消的作业在 **Study → Jobs** 选择后点 **Cancel selected native job**。传统 **Solution** 菜单提供 Start、Stop、Kill。发出停止请求后回作业页核对最终状态。 |
| 作业与恢复资格 | **Study → Jobs** 列作业及其来源。**Residual diagnostics** 查看失败位置与残差历史。原生中断作业在 **Document FE output → Check selected native recovery** 审查资格，满足匹配的已接受检查点时可批准独立的新尝试。首版原生检查点面向受支持的无外部控制 Newmark；独立 Workflow 的杆/梁恢复另有入口。[恢复操作](RECOVERY_OPERATIONS.md) |

工作流分析的覆盖面还需按构建、模型类型和后端核查。结构配置的能力注册包含 TRUSS1/2、BEAM1/2、TRI1/2、QUAD1/2、TETRA1、WEDGE1、HEXA1 和辅助 POINT。注册条目表示可识别的单元，特定分析、材料和几何组合的可用性请查当前预检及实例。公开分析任务和实际派发分别见[问题类型](../../src/range-model-lib/include/rml_problem_type.h)与[求解器派发](../../src/range-solver-lib/src/rsolver.cpp)。

### 其他分析类型从哪里开始

先在 **Study → Analysis setup** 配置任务顺序，再用 **Physics** 给实体赋材料和物理条件，预检通过后求解。以下为源码中可核的典型输入和读数。将不同物理组合用于正式分析前，需在目标构建做单独复验。

| 任务 | 配置起点 | 结果和核对 |
|---|---|---|
| 声学 | 按介质赋材料，在 **Acoustic setup** 按工况配置。激励和边界可用 **Velocity / Velocity potential / Acoustic impedance / Absorbing boundary**。 | 查声压、声压级或质点速度，记录激励和边界设置。[声学理论](../../src/fea/help/theory/en/theory_acoustic.md) |
| 静电 | 对适用的面或线设置 **Electric potential**，按工况加 **Charge density**，检查材料电学属性和电位参考。 | 查电位、电场及适用时的电流密度、焦耳热。可先做独立电场，再加入传热和应力。[热电结构教程](../../src/fea/help/tutorials/en/tutorial_Multiphysics.md) |
| 静磁 | 在任务树先排静电，为静磁提供电流密度。核对磁性材料和导电路径。 | 查磁场并检查供入的电流来源。[静磁求解器](../../src/range-solver-lib/src/rsolvermagnetostatics.cpp) |
| 不可压黏流 | 配流体密度与黏度，按工况设置 **Velocity (inflow)** 或入口流量、出口压力、**Wall** 或 **Wall (frictionless)**。 | 查速度、压力和进出流量，可用截面或流线查看流场。[流体设置示例](../../src/fea/help/tutorials/en/tutorial_Contaminant_dispersion_in_fluids.md) |
| 污染物扩散 | 在粘流任务后加扩散任务。在入口或源设置 **Particle concentration / Particle rate**，瞬态时核对初始浓度。 | 查浓度时程和截面，保留用于输运的流场。[流体污染物教程](../../src/fea/help/tutorials/en/tutorial_Contaminant_dispersion_in_fluids.md) |
| 传热 | 配导热率和适用的比热、密度。按工况设 **Temperature**、热源、面热流或 **Simple convection**。 | 查温度、热通量及热平衡。热应力算例把传热排在应力之前。[热传导理论](../../src/fea/help/theory/en/theory_heat.md) |
| 流体传热 | 在流动任务后添加流体传热，配置热物性、温度及热输入。 | 查流场来源、温度和热通量。[流体传热求解器](../../src/range-solver-lib/src/rsolverfluidheat.cpp) |
| 辐射换热 | 联合传热使用，给对应面添加 **Radiation boundary**，在分析页检查视因子设置。 | 查辐射热量与温度，必要时复核视因子文件。[辐射求解器](../../src/range-solver-lib/src/rsolverradiativeheat.cpp) |
| 网格重构 | 给已有体网格的模型加入 **Mesh reconstruction**，在 **Mesh refinement setup** 选尺寸场变量并设最短、最长边。 | 在副本上检查重构后的三维网格和结果传递，再决定是否复算。[体网格重构实现](../../src/range-solver-lib/src/rsolvermesh.cpp) |

## 6. Results · 结果、核验和导出

| 功能 | 入口与用法 |
|---|---|
| 云图与变形 | **Results → Contours** 选择变量，读色带单位与范围。按需调自动/手动范围、Min/Max、节点显示或其他高级结果项。勾选 **Displacement** 显示变形。输入 **Deformation scale** 后按 Enter 或点 **Apply**，也可 **Fit deformation to model**。位移模值、Y 分量和放大后轮廓应分别标明。 |
| 动画与记录 | **Results → Animation**。单个静力场用 **Play deformation** 查看放大变形并可暂停和拖相位。模态展示随相位变化的振型，频率取自实际结果。瞬态按保存的时间记录播放，可选记录和视频参数后录制。 |
| 作业核验、数值探针 | **Results → Reliability** 查当前文档和修订对应的验算。**More → Native job results** 查看作业、通道和记录。**Probe displacement** 输入物理节点 ID，可取带符号分量。对已校验的结构静力结果，**Probe stress** 输入物理单元 ID。**Show frame** 适用于受支持的场和单元。导出前用 **Hold snapshot** 固定显示，随后可用 **Resume display** 恢复更新。[原生结果与来源](NATIVE_RESULTS.md) |
| 通道曲线、对比和截面 | **Results → Curves / Control comparison** 查通道、读时间和单位后 **Export CSV**。**More** 另有 **Monitoring points / Create cut / Create iso**。**More → Coursework studies → Open study package…** 为专用已算研究包入口，选择 JSON 后检查配套源文件摘要，可看 **Plots / Samples / Marked mesh**，并 **Export samples…**。 |
| 报告与图像 | **Results → Export → Save viewport image… / Create report**；传统 **Report** 可查模型统计、求解日志、收敛和监测点。报告窗口按需选 HTML、Markdown、ODF 或 PDF，结果图带来源、变量、单位、时刻和变形倍率。 |

## 7. 重点功能一 · 可信 Assistant 与故障修复

**配置与本地作业。** 编译启用 Agent 后点 **Assistant**。在 **File → Application settings → Agent** 配置 DeepSeek 或兼容端点、模型和凭据。选中文档后，可从 Assistant 的动作菜单选择 **Check and solve locally…**，进入原生预检。自然语言任务中先核对活动卡片里的目标模型、拟改内容及批准范围，再确认。用作业编号、实际回读和结果文件核验输出。提供商凭据由用户配置，截图和练习文件省略凭据。

**修复失败作业。** 在 **Job monitor** 找到 **Failed**。具备修复资格时点 **Repair with Assistant**，也可从残差诊断送出诊断草稿。其他失败作业先读日志和残差，再在原模型副本核对条件。示例中的材料缺热膨胀系数是预检警告，真正造成静力失败的是 51 个柱脚节点缺少要求的固支。分别审核诊断、目标点组、约束修改与复算，最后比对两次作业号和接受结果。12 月 8 日的记录包含真实 DeepSeek 及本地复算。[课程实测与截图索引](../rounds/2026-12-08-coursework-interface/beamer/README.md)

12 月 10 日实拍中，Assistant 先请求确认三向固支，修改模型与提交新作业分别审批。完整步骤见[课程手册的失败作业教程](../rounds/2026-12-10-user-manual/COURSE_ATTACHMENT.md)。

![修复柱脚后的复算预览，画布中的三处固定端与右侧 Apply 按钮](../rounds/2026-12-10-user-manual/figures/A03-rerun.png)

**从空项目新建、计算和检查。** 使用手册中给出的 L 形平面应力支架提示，核对轮廓、厚度、单位、材料、底边约束和右上顶点集中力。批准粗网格方案并求解，结果出现后在同一会话发送 **检查结果**。若建议局部细化，核对内角的实际位置、细化半径、单元数及独立输出文档，再批准复算。已存留的原生复算从 90 到 218 个 TRI1，离开载荷点的固定参考位置位移从 0.181308 到 0.197989 mm。细网格参考仍有差异，尖角应力峰值和过渡单元质量都要单独观察。[完整输入与工具范围](AGENT_OPERATIONS.md) · [两轮验收及参考网格](../rounds/2026-12-10-agent-planar-study/README.md)

**任务管理。** 输入区选择模型、effort 和权限，查看流式活动与信息。Assistant 显示当前选中文档的已核验结果场时，主窗口可自动切到 **Results**。已有历史的构建可按会话手册使用历史、分支和只读旁路。停止 Assistant 后到作业页检查已提交计算。对结果未知的执行先查该操作及原作业，再决定是否重试。[Agent 操作](AGENT_OPERATIONS.md) · [会话](CONVERSATIONS.md) · [任务计划](TASK_PLANS.md)

## 8. 重点功能二 · 局部自适应网格与双孔框架

1. 打开 [08-gmsh-adaptive-seed-A.rbm](../../src/fea/examples/coursework-141/models/08-gmsh-adaptive-seed-A.rbm) 的可写副本。**Mesh → Adaptive refinement**，看适用性检查。此入口适用于单一 TRI1、TRI2 或 QUAD1 的受支持平面线弹性静力网格。
2. 设 **Adaptive target** 后点 **Start adaptive**。没有核对过的基准结果时先求解基准网格。蓝色斜线标出本轮局部平衡指标贡献大的单元。细化会同时处理共享边和物理归属。受力和反力应与新网格、自重和边界对应。
3. 查看每轮单元数、归一化指标、固定位置的位移和停止原因。08 示范在 20% 目标下从 604 增至 688 个 TRI2，指标从 51.22% 降到 37.67%，达到求解预算时停止。四段梁顶机柜力合计 840 N，三柱脚竖向反力约 1201.429 N，包含自重的贡献。通过 **Open latest result** 打开复算结果。用同一物理位置和更细网格验证位移敏感性。[算法适用范围、曲边保留与原生复算](../rounds/2026-12-08-coursework-interface/二维网格自适应.md)

![达到三次求解预算时的局部自适应窗口，显示第 2 轮指标与 Open latest result](../rounds/2026-12-10-user-manual/figures/R03.png)

**孔位比较。** 用随包 06、07 对比无孔和终选布局的相同档次细网格，09 查看已求解云图。梁顶最大下挠 0.945935 mm 来自正式细网格提取的节点组最大 `−Uy`，梁底 M 点下挠为 0.930521 mm。重新提交对应模型后，可对已登记作业用 **Probe displacement** 复核某个物理节点的 Y 分量。云图的 **Displacement** 默认显示位移模长。GUI 用于设置、复算和查看方案，候选生成和正式排序见课程记录。[随包模型与正式细网格数据](../../src/fea/examples/coursework-141/README.md)

## 9. 重点功能三 · 动力学、压电闭环及在线观测

### 原生压电悬臂

打开带配方的悬臂 RBM，**Physics → Piezo control → Edit experiment…**。依次核对装置与材料、极化轴、电极和传感器、边界和初态、时间与激励、模态和阻尼、**Controllers / state source**。根据要研究的方案选择无控、LQR 或 MPC，并注明使用仿真全状态投影还是选定传感器信号。工作台还可按配方使用速度反馈、PI/PD/PID、离散状态空间或外部控制器。原生装置按受支持的 TRUSS1、BEAM1、QUAD1、TETRA1、仿射 HEXA1 单元族和具体拓扑核对，三维电极与网格假设见[压电外部接口与适用范围](../rounds/2026-10-12-piezo-delivery/design/PIEZO_EXTERNAL_INTERFACES_DESIGN.md)。

修改配方后用 **Preview experiment → Confirm preview** 保存，再点 **Run saved**。直接打开随包配方时，从 **Run saved** 开始。核对运行预检与警告，完成后在 **Accepted results** 用 **Open native result / accepted records…** 选接受记录并 **Export CSV…**。比较已有结果时，在 **Results → Control comparison** 导入随包 `cantilever-none.csv`、`cantilever-LQR.csv`、`cantilever-MPC.csv`。选择 `node:5:displacement:Z`，用 **Linked plots** 看曲线，用 **All paired samples** 看逐点值。在同一 0.0002–0.332 s 区间，1660 个配对点的末端位移 RMS 为 0.684757、0.478869、0.446974 mm。并排检查实际电压、限幅和比较时间窗。[随包悬臂对比](../../src/fea/examples/coursework-141/README.md) · [压电配方与接口](AGENT_OPERATIONS.md)

![MPC 预设运行前的控制步、预测周期与状态来源](../rounds/2026-12-10-user-manual/figures/P02.png)

### 固定臂根索网天线

选中 `antenna.rbm` 后点 **Physics → Control workbench…**，或在独立窗口点 **Open project or model…** 打开 `antenna-ringdown.rcontrol`。**Setup** 核对工作点、物理测点和端口 ID，**Pushrod** 配置执行器，**Load** 设置锤击或导入 **Force history CSV**，**Controller** 核对采样、反馈、噪声和电压限幅。

点 **Run**，在 **Scope → Observed displacement** 选 **Probe node N5 / Direction Z**，也可在运行中看应变或推杆电压，检查 **Samples**。**Save project…** 保存可重开的 `.rcontrol`，**Export traces… / Export receipt…** 分别导出时程、工况和读数。120 s 双杆演示内，N5 在 90–120 s 的峰峰值从 0.443221 降到 0.089442 mm。前网面形误差在全程 0–120 s 的时间 RMS 从 0.01595 升至 0.32907 µm。该后端识别随包天线的参考网格及六分量固支臂根。[模型、载荷和闭环复算](../../src/fea/examples/antenna-control/README.md)

在随包天线还可选全阶切线、模态降阶或 **Nonlinear FE**。用 `hammer-1Ns.json` 打开强敲击算例，核对脉宽、冲量和 **Nonlinear FE**，然后执行 **Run**。依次查看 **Minimum cable tension**、E437 应变、N5 位移、电压与步进收据，观察松索和控制限幅。

### 外部输入及独立杆梁工作流

原生压电的外部控制器在 **External controller connection** 核对协议、外部程序版本和输入输出，再 **Reload files and freeze external program identity → Test connection (handshake only)**，通过后仍需预览并运行一次数值实验以校核受力和响应。天线桌面 **Force history CSV** 接受 `time_s,force_n` 或 `time_s,fx_n,fy_n,fz_n`，时间非负且严格递增；在线力回调走天线的 Python API。实际硬件性能须由对应实验验证。[控制器适配](CONTROLLER_ADAPTERS.md) · [天线外力格式](../../src/fea/examples/antenna-control/README.md#对接外部时变载荷)

**Study → Jobs → Modules → Experiment** 可进入独立 **Dynamics & control**，选择四杆或悬臂参考构型，打开工作区，设置步长、步数与目标阻尼，预览配置及 active/passive 计算后确认。结合 **Live monitor / Workflow FE output / Compare curves** 看接受步数据、独立参考及对照。工作台有当前文档支持项时，用 **Use current document snapshot** 显式绑定，并核对来源。[参考控制流程](CONTROL_WORKFLOW.md) · [当前文档与结果](NATIVE_RESULTS.md)

## 10. 高级使用、设置与排错

| 功能 | 操作与查阅入口 |
|---|---|
| 基础求解命令行 | 从可写练习副本执行 `fea-solver --file=practice.rbm --log-file=study.log`，按需加 `--nthreads=N`。运行前确认源和工作目录，完成后以日志和结果回读为准。传统命令行可能把工作模型路径改写成结果链接。 |
| 静力延拓 | 用 `range-model-command` 对参数作 **dry-run** 核对，输出独立已配置模型后，通过 `fea-solver --continuation-output=…` 运行。当前操作范围为受支持的无控制、等温 TRUSS1 比例恒载问题；从检查点续算需要相同来源与求解器。[配置示例、恢复与接受记录](NATIVE_MODEL_OPERATIONS.md#静力弧长延拓-cli) |
| 离线线性模型、外部控制及其他开发接口 | 线性化和频响用 Stage 9 的工作点输出与 Python 示例。文件模型编辑用 `range-model-command` 或 `NativeDocumentClient`。外部控制、准静态结构和热接口需匹配协议及后端。GUI 会话、文件模型、独立工作区各有自己的目标标识。[Stage 9 示例](../../src/fea-solver/examples/stage9) · [原生文档 SDK](NATIVE_DOCUMENT_SDK.md) · [控制器适配](CONTROLLER_ADAPTERS.md) · [类型化 FE 控制](TYPED_FE_CONTROL.md) |
| 工作流自动化和扩展 | 独立工作区使用 [Workflow SDK](WORKFLOW_SDK.md)，可查询运行、产物、恢复或批量任务。计划模板、参数扫描与扩展分别见 [任务计划](TASK_PLANS.md)、[扩展 SDK](EXTENSION_SDK.md)、[应用服务](APPLICATION_SERVICE.md) 和 [控制配置](CONTROL_PROFILES.md)。 |
| 查看并使用扩展 | **Panels → Extensions**，刷新并选扩展或候选，核对运行时信任状态和版本。先看 **Preview validation**，满足条件后再走 **Preview activation**。使用已激活版本时通过 **Preview feature run** 选择来源并审阅固定输入。[扩展 SDK](EXTENSION_SDK.md) |
| 云端会话和文件 | **Cloud → Cloud session manager** 连接并选择可用会话，再到 **Cloud file manager** 查看该会话的文件及其可用操作。入口依赖已部署的服务和有效会话。 |
| 首选项和帮助 | **File → Application settings** 查求解器位置、线程、撤销设置、外观、用户、网络、路径、快捷键和编译可用的 Agent 设置。顶栏 **Theme** 可切换主题。**Help → Help** 提供 General / Tutorials / Theory，另有版本、许可和发行说明入口。 |

常见故障按下列顺序定位。

- **选不中边或节点**。先切换 **Select** 的实体类型，查看是否只有网格预选，再将目标创建为物理实体组。通过 **Applied to** 核对作用范围。
- **材料警告或刚度奇异**。先读预检与失败日志，再检查目标实体的材料、截面、约束和方向。多个提示同时出现时分别按诊断因果核验。
- **求解成功却看不到结果**。核对所开的是输入还是作业结果、所选作业的文档与修订、结果量及记录；在 **Study → Jobs** 或 **Results → More → Native job results** 打开该作业的结果。
- **网格目标未达到**。查看停止原因、尝试次数、载荷传递和固定探针变化；需要更有说服力的位移比较时另做更细参考。
- **窗口中缺少 Agent 或 Gmsh**。查看构建包与部署项。检查 Agent 功能开关、密钥和端点，或 Gmsh helper / 可执行程序是否可用。
- **中断或输出来源不明**。先查作业、修订、是否有可恢复检查点和已接受记录，按恢复窗口结果决定是否批准新尝试。

## 附录 · 文件与验证状态

| 文件或视图 | 用途与验收线索 |
|---|---|
| `.rbm/.ram` 模型和结果 | 保留输入、作业和结果关联。曲边圆元数据示例 08 使用支持该字段的当前格式，旧构建打开前请核对兼容性。 |
| `.ras` 会话、项目工作区与快照 | 会话管理打开的模型，项目目录记录文档、修订、身份和快照。备份项目时保留引用的实际数据和结果。 |
| `.rcontrol`、控制配置、CSV 与 JSON 收据 | 便携工程用于重开和复算，CSV 用于审阅数值，收据提供模型来源、设置和统计。保存每个对照条件对应的时间窗和通道。 |
| 当前验证范围 | 基础框架、指定平面自适应、真实 Agent 两轮支架、原生悬臂压电、固定天线在各自既有 Linux 记录中有专项证据。部分 Windows MSVC 构建与功能测试已有记录，原生解压包的现场启动和完整回归仍需对应版本验证。静态变形播放有 Linux 软件 OpenGL 记录，性能以目标图形环境核验为准。 |

手册制作依据见[商业软件调研](../rounds/2026-12-10-user-manual/README.md)和[截图清单](../rounds/2026-12-10-user-manual/SCREENSHOTS.md)。GUI 菜单以[主窗口定义](../../src/fea/src/main_window.cpp)和[动作实现](../../src/fea/src/action.cpp)为准。旧版英文[内置帮助](../../src/fea/help)可供查阅通用概念及旧界面教程。
