# Range FEA 当前能力审计

审计日期为 2026-12-01。本文给出实例、代码入口和验收范围，可与[长周期路线图](README.md)对照检视。后续每次扩大支持范围时更新对应条目、分支及复算证据。

| 基线 | 本轮核对结果 |
| --- | --- |
| 开发 `codex/coursework-gui` | 审计起点 `2afcc6d`。包括原生四自由度被动锚点、三坐标降阶、索事件闭环检验、历史电荷观测、时空预算研究和最近回归。 |
| 本机课程 `main`、`origin/codex/coursework-demo` | `b4909c0`。课程清单和操作手册位于演示分支，已验证教材包使用其所记载的构建和源快照。 |
| `origin/main` 跟踪引用 | `6994854`。课程分支发布和产品主线集成需要各自的提交及验收记录。 |
| 两条线的关系 | 分叉点 `45ee62d`。课程侧 2 个独有提交，开发侧 12 个。两侧的 `src/` 树对象同为 `63f7af2`，差异在文档与基准脚本。比较后再选择迁移内容，未来若源码分叉则分别复测。 |

本轮在开发起点复跑了 18 项 CI 元数据检查、66 项非线性压电 Python 回归和 13 项目标网格与瞬态 Python 回归，全部通过。数值运行时为 Python 3.13.5、NumPy 2.2.6、SciPy 1.15.3。证据与子模块身份在 `artifacts/range-fea-roadmap-20261201/baseline/verification.json`。此处的复跑计数对应三个指定的 Python 测试目录。原生、桌面和安装证据使用各自的快照与平台。两条 Windows 回归在 19:46 SGT 的查询中仍在运行。[开发分支 Windows 回归](https://github.com/peizanjia/range-fea/actions/runs/46637289932) · [演示分支 Windows 回归](https://github.com/peizanjia/range-fea/actions/runs/46619749077)

M0 启动了独立 Linux Release 构建，CMake 选用 GCC 15.2.0、Qt 6.10.2 和 Python 3.14.4。CTest 注册 240 项，236 项适用的必测注册核对通过。10 项由 Windows 私有 Python 目录启用的用例继续留在原 CI 清单。新编译的 `tst_solver_stress`、`tst_structural_truss_assembly`、`tst_structural_truss_dynamics` 三组实际执行均通过。配置、测试清单与 JUnit 日志在 `artifacts/range-fea-roadmap-20261201/native-m0/`。

下面的状态以功能入口和指定范围为准。**演示通过**有可复跑的课程或桌面路径，**限定验证**覆盖指定模型、接口或运行环境，**研究**已有原型或负结果，**待开发**是本轮未找到可用求解入口或验收的能力。旧测试计数与当前复跑独立记录。

## 桌面工作流、数据与交付

| 能力 | 已实现的入口或执行范围 | 验收现状与下一缺口 |
| --- | --- | --- |
| 项目、多文档与来源 | 模型新建、打开、保存、另存、原生快照、项目目录、文档身份及选区关联。支持典型 RBM、表面 TMSH/STL 输入、几何编辑和撤销／重做。 | **演示通过。** 从表面及冻结模型出发已有复跑。多工况研究的结果树、跨项目引用与所有旧入口的版本行为仍需逐条核对。[项目目录](../../reference/PROJECT_CATALOG.md) |
| 几何、材料与网格 | 内置图元与实体操作、材料及截面分配、闭合表面 TetGen 体网格。受管候选网格可查询源并预览候选和审批。 | **演示通过／限定验证。** 课程 Linux 路线使用 TetGen。受管 Gmsh 候选的外部生成依赖已配置 Windows Worker，重绑已有指定模型和操作范围。通用 CAD 参数化及 Linux Worker 属单独工程。[原生模型操作](../../reference/NATIVE_MODEL_OPERATIONS.md) · [WF-14](../2026-10-08-workflow-delivery/acceptance/WF-14.md) |
| 物理设置 | 五工作区里的边界、初始、环境条件及任务设置。可检查选区和单位。求解确认、材料检查、载荷与支承视口标注已有实装。 | **演示通过。** 典型载荷、支承和可见窗口已复验。广义相互作用的配置、预览和冲突诊断需新做操作故事。[GUI 验收](../2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md) |
| 求解作业 | 从桌面和 CLI 运行原生求解。作业绑定冻结源，进度、日志、取消、输出核验和重新打开可追溯。 | **演示通过／限定验证。** 取消和结果读取有回归。恢复依赖能认证的接受态、版本和指定分析类型。夜间批量、运行失败、跨源和兼容恢复需独立矩阵。[作业与模型](../../reference/NATIVE_MODEL_OPERATIONS.md) · [恢复](../../reference/RECOVERY_OPERATIONS.md) |
| 空间结果 | 位移／应力云图、变形、色标、剖切、等值面等入口和报告。部分原生静力／瞬态终帧可定位对应云图。 | **演示通过／限定验证。** 梁位移、剖切及 PNG/PDF 已实机验证。较早接受帧、紧凑时程、节点与积分点／单元不同的渲染和查询口径要显式相容。[原生结果接口](../../reference/NATIVE_RESULTS.md) · [结果页](../../../src/fea/src/native_results_widget.cpp) |
| 时程、探针和工况比较 | 原生节点探针、接受记录与 CSV。控制工况对照校对单位、来源和采样时钟，显示请求与施加电压。课程包同步图、游标和样本表，可核查内容摘要。 | **演示通过。** 静力节点、模态频率、梁的三工况和索预报包已核对；M1 统一作业和帧选择，扩展更多结果场、空间／紧凑记录互通及比较输入不一致的交互。[时程比较](../../../src/fea/src/series_workbench_widget.cpp) · [课程场景](../../../src/fea/src/coursework_study_widget.cpp) |
| 动画与布局 | 真正的空间记录播放、稀疏帧定位、振型相位、PNG 序列与 MP4。五工作区、深浅主题、窄窗及布局恢复。 | **演示通过。** 第四阶模态 30 帧成片为 1.250 s。已有 960×600 和 150% 缩放复验及六张设计目标图。实机复验还需覆盖主题、键盘、结果缓存和失败重试。[视觉验收目标](../2026-11-07-manual-gui/plans/COURSEWORK_GUI_REDESIGN.md#效果图与验收目标) · [桌面复跑](../2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md) |
| 构建、安装与运行时 | CMake 配置要求 Qt 6.10 起，Windows 回归配置用 Qt 6.11.1、MSVC 和项目私有 Python。主 CI 配有 Linux/macOS/Windows，另有独立 Windows unsigned 流程。安装文档有路径白名单测试。 | **Linux 指定环境已验证，跨平台交付待补。** Windows 无签名回归、干净机安装、静态候选、原生 Python 桥及外部 Worker 分别出收据。macOS 的打包及当前端到端验证需单列。[构建配置](../../../src/CMakeLists.txt) · [CI 验收](../../development/CI_VALIDATION.md) · [Windows 工作流](../../../.github/workflows/windows-regression.yml) |

## 求解内核、相互作用与非线性

| 能力 | 当前支持与入口 | 验收和边界 |
| --- | --- | --- |
| 结构静力与应力 | 小位移线弹性。TRUSS1/2、BEAM1/2、TRI1/2、QUAD1/2、TETRA1、WEDGE1、HEXA1 注册结构算例。平面应力、平面应变和轴对称各有适用构形。BEAM2 的装配走两段 BEAM1。 | **演示通过／限定验证。** 有杆梁、扭转、补片、体单元和模态用例。逐单元／分析组合验收。平面应变 σzz 与等效应力的历史后处理缺项优先在当前源码重现，尖角应力需另做固定位置或区平均核验。[单元描述](../../../src/range-model-lib/src/rml_element_descriptor.cpp) · [结构测试](../../../src/range-solver-lib/tests/tst_solver_stress.cpp) · [平面应变独立核验](../2026-11-18-coursework-plane-strain/RELIABILITY.md) |
| 模态、二阶瞬态与阻尼 | M/C/K、模态、Newmark、广义 α 和带稳定步长检查的中心差分；Rayleigh 和限定模态阻尼。支持部分支承时程、反力和物理量记录。 | **限定验证。** 分开核对旧一阶通路、当前二阶通路和原生压电。联立 MPC、转动反力、移动支承与模态阻尼已有明确组合限制。[结构动力学](../../development/playbooks/structural_dynamics.md) |
| 线性运动约束 | 线性 MPC、刚体耦合、分布耦合、容差内最近节点 Tie 可展开为约束方程。 | **限定验证。** 源码与指定求解器案例支持这些约束。GUI 创建表单、实体选择、受力传递和冲突检验需实测。有限转动连接与面接触需要各自的算子和定义。[相互作用合同](../../../src/range-model-lib/include/rml_structural_interaction.h) · [阶段技术说明](../2026-09-20-structural-foundation/design/TECHNICAL_ROUTE_STAGE4.md) |
| 几何非线性桁架与索 | TRUSS1 随当前弦长和方向更新内力及切线，包含被动轴向、有效压电和仅受拉索。专门的静力、混合非线性动力与原生轴向压电路线。 | **演示通过／限定验证。** 四自由度 1/100 mm 零电压各 600 步，后者六个索事件与独立参考同采样点。CW-07 另外有保持参考长度命令、规定 C² 移动锚点、反力／功、回滚与续算证据。固定拓扑、轴向材料与约束组合依各专用适配器。[几何装配](../../../src/range-solver-lib/include/rstructural_truss_assembly.h) · [CW 原生混合路径](../2026-10-11-control-workbench/acceptance/CW-native-mixed-20261011.md) · [四自由度基准](../2026-11-19-coursework-innovations/COURSEWORK_REDUCED_CABLE_CONTROL_PLAN.md) |
| 载荷路径和极限点 | 已有浅桁架弧长基准。外部延拓器调用 Range TRUSS1 原生内力和切线，非对称算例可横移并越过折点。 | **限定验证。** 对称基准第一极限载荷约 127.042 N、位移约 63.719 mm。普通 Study、分支切换、动态跳跃和连续体延拓需独立实现或验证。[弧长基准](../../../scripts/benchmark/truss-arc-length/README.md) |
| 热、热结构与其他传统物理 | CLI 的全注册模式可调用导热、辐射、流体、流体传热、颗粒、声学、静电和静磁等求解模块。限定热膨胀、热预应力模态及共线热机有专项记录。结构产品 profile 只开放其定义的任务。 | **各物理项成熟度不同。** 使用杆导热解析、梁热预应力、声学管道等已有证据。POTENTIAL 和独立 WAVE 占位项需要从能力广告中标清。广义双向非线性耦合、跨网格状态转移和各物理流完整交付另验。[入口分流](../../../src/range-solver-lib/src/rsolver.cpp) · [结构 profile](../../../src/range-model-lib/src/rml_structural_product_profile.cpp) |
| 大转动梁、连续体有限应变 | 当前主结构路径以线弹性小变形为主，TRUSS1 几何非线性有专用入口。 | **待开发。** 从大转动梁和一种二维有限变形单元起步。验收客观性、一致切线、路径与网格收敛后再扩展到 3D 实体／壳。 |
| 本构非线性 | 现有材料表、弹性输入、热应变与受限温度相关参数可复用模型层。 | **待开发。** 需新增材料积分点状态与试算／提交／回滚，依次完成单轴塑性、J2 及独立超弹性工作包。 |
| 接触与其他非线性相互作用 | 用户可在限定线性约束中表达 Tie 和运动耦合。仅受拉索提供了构件内的松紧分支例子。 | **待开发。** 初版选择二维无摩擦接触，验证开闭、法向穿透、接触力和能量，随后才扩 3D 面对面及摩擦。 |

## 压电、降阶与目标导向误差控制

| 能力 | 已通过的范围 | 待解决的问题或失败证据 |
| --- | --- | --- |
| 压电配置、全阶响应与 ROM 决策 | 保存端口、模态、阻尼、控制源和执行器配置，有原生轴向和分层梁／板等受限路线。线性悬臂梁 1,660 步三工况的原生 FE 位移 RMS 降幅约 30.07% / 34.73%。控制由单模态 ROM 计算，使用仿真 FE 状态投影。 | **演示通过／限定验证。** 真实传感、硬实时和复杂电路仍需证明。电压端口、求解时钟、控制采样、请求/施加电压、限幅限速和状态反馈来源逐项登记。[压电交付范围](../2026-10-12-piezo-delivery/README.md) · [课程复算](../2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md) |
| 同输入几何／截断对照与独立闭环 | 2 个原生自由度混合桁架对小／大扰动完成 600 步，同一实际电压可重放非线性全阶、固定切线全阶和 ROM。100 mm 合成案例的理想电荷反馈 LQR/MPC 原生降幅为 55.94% / 57.56%。 | **演示通过。** 不同反馈组的 LQR 权重曾不同，传感改动和权重效应仍需同配置消融。四自由度被动已有原生锚点，非零同输入与低阶传感闭环需接续专项验收。[非线性压电复算](../../../scripts/benchmark/nonlinear-piezo/README.md) |
| 索状态预测和事件 MPC | 2 坐标同输入预测旧留出 F1=1，重复被动大扰动宏 F1 约 0.998。24 个原生闭环作业完成 600 步和 120 个电荷回调。 | **预测限定验证，闭环研究门限未通过。** 2 坐标覆盖原试件的全部机械坐标。事件 MPC 中位改进约 0.346%，最差恶化约 63.7%。孤立回调 p95 32.1 ms 与原生总控制步不同。先拆清迟到回退、观测漂移、模式错配和控制决策。[索事件计划](../2026-11-19-coursework-innovations/COURSEWORK_EVENT_AWARE_CONTROL_PLAN.md) |
| 真降阶与截断补偿 | 4→2、4→3 的多组基底、初值消融、静力恢复和附加尾部惯性诊断均可复算。六状态静力修正 90 mm 获 F1=1，四组大扰动的 A 点 Y 位移相对全阶参考的 RMS 预测误差下降。 | **研究。** 97／115 mm 仍未达到 0.80。八状态尾部惯性对照保留了与全阶相同的状态数。直接保留 A 点投影或拟合 B 初值均未解决独立时间推进。[四自由度与截断修正](../2026-11-19-coursework-innovations/COURSEWORK_REDUCED_CABLE_CONTROL_PLAN.md) |
| 电荷观测与预测区间 | 现有合成读数观测器和按接受电压校正。局部线性模型在指定先验和噪声下，单／双通道分别以 1.0／0.5 s 历史达到未来 0.2 s 半宽门限。 | **研究。** 非线性回放最优覆盖 8/14，残差筛选后可判样本 2/10 错分支，其余配置临界处全拒判。必须用分支非线性模型和相互独立的噪声／模型误差标定，尚无四自由度电荷反馈闭环资格。[电荷筛查和迁移](../2026-11-19-coursework-innovations/COURSEWORK_REDUCED_CABLE_CONTROL_PLAN.md#历史电荷对-02-秒索力预测的信息量) |
| 有效参数辨识 | 合成单模态刚度与阻尼，两种试验增加敏感性秩，留出轨迹误差从 348.34 µm 降至 0.851 µm。 | **限定验证。** 有效模态乘子与材料／硬件参数各有不同可辨识条件。未来用多频响应、合成噪声和盲扰动评估置信区间与模型误差。[辨识说明与代码](../2026-11-19-coursework-innovations/README.md) |
| 静力 DWR | 线弹性三节点平面应变制造解。原生原问题和两个伴随与独立离散解交叉核验，显式带符号贡献和局部共形细化，换目标会改变标记。课程页面播放核验结果。 | **限定验证。** 节点等效载荷版本；五材料界面、边界载荷重新绑定、通用在线修复、成本优势和非线性误差单独验证。[原生 DWR 入口](../../../scripts/benchmark/goal-oriented-mesh/NATIVE_CHECK.md) |
| 瞬态目标与时空预算 | 9 组原生积分内核验证，观测阶 2.007–2.163。8×8 紧凑载荷原生 MODEL 路线完成 400 步，目标对同载荷参考的最大差约 1.17×10⁻¹⁶ m。 | **轨迹限定验证，预算研究门限未通过。** 非嵌套估计效能 0.313、0.411，一组符号错，三个等工作量试验均未达优势门限。[时空预算记录](../2026-11-19-coursework-innovations/COURSEWORK_SPACE_TIME_BUDGET_PLAN.md) |

## Agent、受信计算与可恢复扩展

| 能力 | 当前入口与验证范围 | 路线图应处理的缺口 |
| --- | --- | --- |
| Agent 对话与工具 | GUI 可用已配置的 DeepSeek／OpenAI-compatible HTTPS 供应商。工具有 schema、预算、文档身份与操作生命周期。源码附有确定性响应和 runner 测试。 | 分开验收工具重放和真实供应商。网络、供应商质量、脱网无 LLM 的确定性模式以各自收据标记。[Agent 操作](../../reference/AGENT_OPERATIONS.md) · [Runner](../../../src/fea/src/agent_task_runner.cpp) |
| 统一命令、审批与结果 | Host 实际接线模型预览、批准、编辑、冻结与提交，结果 broker 查输入快照和接受记录。可信杆／悬臂梁能查模型、诊断、走限定试验。 | 逐步让手动 GUI、CLI、SDK 和 Agent 通过同一受支持的 schema/服务；上下文失效、已关闭文档、双文档同名、旧批注、冲突和取消有负例。[应用服务](../../reference/APPLICATION_SERVICE.md) · [Host 实现](../../../src/fea/src/model_command_host.cpp) |
| 通用流程规划 | 已有任务 DAG、条件和持久运行管理。现有 Python 任务目录主要绑定工作流配置／运行及几个结果操作，控制文档桥覆盖限定杆／梁拓扑。 | 扩展到同一可靠的几何→网格→材料／边界→研究→求解→结果→报告流程。每类能力绑定物理范围、操作目标和结构化失败。[任务计划](../../reference/TASK_PLANS.md) · [运行目录](../../../src/range-workflow/python/range_workflow/task_runtime.py) |
| 残差驱动修复 | 有失败诊断、独立核验、守卫授权内的网格修复候选与复算。指定原生压电结果可提出半步长候选。物理差异、授权、预算与发布链已有实现。 | **限定验证。** 每条候选均需对应误差类别、证据、可比结果和停止条件。扩到目标加密、时间误差、间隙或材料模型的候选需分别建立误差模型和授权范围。[受限修复路线](../2026-11-07-residual-repair/README.md) · [受信 Agent 阶段](../2026-10-21-trusted-computation/plans/TRUSTED_COMPUTATION_AGENT_PLAN.md) |
| 恢复和长期结果 | 有已接受状态、原生检查点、范围校核和版本约束。可追溯保存与不可变快照的语义。 | 指定作业版本和算例验证中断、读回、续算及重复提交；超大时程与安装机恢复要另验。WF10 的 20k 首图 5 s 门限仍未关闭。[WF10 记录](../2026-10-08-workflow-delivery/checkpoints/wf10_long_series_unclosed.md) · [恢复操作](../../reference/RECOVERY_OPERATIONS.md) |
| 扩展、供应商与隔离 | 已有受信扩展路径、包和测试夹具，计算与工具接口可分层使用。 | WF11 供应商生成和 WF12 Windows LPAC 隔离门限未关闭，WF13 产品发布汇合待做。WF01–09、WF14 的 done 适用各自验收矩阵。可信 Agent、WF、CW 和 PC 的状态继续引用各自台账。[WF 集成验收](../2026-10-08-workflow-delivery/acceptance/WORKFLOW_INTEGRATED_SCOPE.md) · [状态清单](../2026-10-08-workflow-delivery/plans/workflow_delivery_plan.json) |

### 既有交付台账

| 台账 | 要保留的验收边界 |
| --- | --- |
| Trusted Computation Agent | 历史 Stage 0–5 已有受限证据；Stage 6–8 的未验收或未实施项按各自记录。课程回放与实际供应商试验保持各自证据。[源码交接状态](../2026-10-30-source-handoff/acceptance/phase-checkpoint-20261030.md) |
| CW 结构控制工作台 | 模型配置、原生路径、控制桥与工作台按各阶段验证。有限拓扑和恢复用例的通过范围随求解路径记录。[CW 验收](../2026-10-11-control-workbench/README.md) |
| PC 压电交付 | 阶段台账为 PC-00 完成、PC-01–11 计划中，整体 `productComplete=false`。原 20k 求解记录有持久结果登记缺口。PC-11 的源码、许可、私有运行时、安装后杆／梁／板路径需要各自凭证。WF10 的曲线／CSV 性能试验是另一条要求。[PC 台账](../../piezo_control_plan.json) · [原压电交接](../2026-10-12-piezo-delivery/handoff/PIEZO_CONTROL_CONTINUATION_HANDOFF.md) |

## 优先解决的事实差距

1. **数值输出口径。** M0.3 已用同一新构建复现平面应变的应力问题，并发现温差胀缩的原生位移亦有偏差。下表给出首批可反复验证的反例。多材料尖角峰值继续按网格敏感性解释。
2. **证明同一来源与更改后的真实能力。** 本机已有演示复跑，开发侧基准扩展和 Windows 在跑。先固定来源、能力声明、当前 CTest 清单和作业状态，才能在后续阶段判定回归。
3. **把研究失败转成可复验目标。** 分别用采样回放隔离大扰动闭环退化、分支感知观测校准、带符号空间误差估计及等成本预算。达到门限的能力再接原生入口。
4. **纠正文档漂移。** 部分现行手册仍使用早期 WF03–05 尚未完成的文字。核对现有动作、验收范围和失败条件后逐项更新，历史记录保留各自源版本。

### M0.3 膜条反例

从结构回归夹具复用膜条、载荷与约束，按三维各向同性弹性公式计算期望。三组平面应力对照通过。等温 TRI3 和 QUAD4 的轴向位移与解析一致，面外应力与等效应力不符。带 50 K 温差的 QUAD4 平面应变另有热伸长偏差。

| 对照量 | 原生 | 独立参考 |
| --- | ---: | ---: |
| 等温平面应变 σzz | 0 kPa | 166.667 kPa |
| 等温平面应变 von Mises | 440.959 kPa | 333.333 kPa |
| 热平面应变端位移 | 1.600 mm | 2.000 mm |
| 热平面应变 von Mises | 128 MPa | 160 MPa |

复现数据在 `artifacts/range-fea-roadmap-20261201/native-m0/plane-strain-reproduction/verification.json`，可用同目录上一级的 `plane_strain_probe.py` 重做。后续分别修改应力恢复与热载荷装配，加入平面应力、轴对称和温差反例。[现有夹具](../../../src/range-solver-lib/tests/tst_solver_stress.cpp) · [恢复实现](../../../src/range-solver-lib/src/rsolverstress.cpp)
